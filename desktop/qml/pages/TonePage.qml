pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Dialogs
import QtQuick.Layouts
import PhaseChord

Item {
    id: root
    objectName: "tonePage"
    property ThemeManager theme: PcTheme
    required property ToneViewModel viewModel

    Component.onCompleted: {
        if (viewModel) viewModel.setActive(visible)
    }

    onVisibleChanged: {
        if (viewModel) viewModel.setActive(visible)
    }

    component ToneNumberField: Rectangle {
        id: numRoot
        property ThemeManager theme: root.theme
        property alias text: numInput.text
        property string unitText: ""
        property bool invalid: false
        property string accessibleName: ""
        signal textEdited(string text)

        implicitWidth: 112
        implicitHeight: 30
        radius: 5
        color: !enabled
               ? theme.disabledSurface
               : (invalid ? theme.statusDangerBg : theme.surface)
        border.width: (numInput.activeFocus || invalid) ? 2 : 1
        border.color: {
            if (invalid) return theme.statusDangerInk
            if (numInput.activeFocus) return theme.focusColor
            if (!enabled) return theme.disabledLine
            return numHover.hovered ? theme.controlHoverLine : theme.controlLine
        }

        HoverHandler { id: numHover }

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 7
            anchors.rightMargin: 7
            spacing: 4

            T.TextField {
                id: numInput
                Layout.fillWidth: true
                Layout.fillHeight: true
                enabled: numRoot.enabled
                font.family: "Consolas"
                font.pixelSize: 13
                horizontalAlignment: TextInput.AlignRight
                verticalAlignment: TextInput.AlignVCenter
                color: !numRoot.enabled
                       ? numRoot.theme.disabledText
                       : (numRoot.invalid ? numRoot.theme.statusDangerInk : numRoot.theme.controlText)
                selectionColor: numRoot.theme.selectionBackground
                selectedTextColor: numRoot.theme.selectionText
                selectByMouse: true
                background: null
                Accessible.name: numRoot.accessibleName
                onTextEdited: numRoot.textEdited(text)
            }

            Text {
                visible: numRoot.unitText.length > 0
                text: numRoot.unitText
                color: numRoot.theme.mutedText
                font.pixelSize: 12
            }
        }
    }

    FileDialog {
        id: audioFileDialog
        title: "选择音频文件"
        nameFilters: ["音频文件 (*.wav *.m4a *.mp3 *.flac *.ogg)", "所有文件 (*)"]
        onAccepted: root.viewModel.setAudioFileUrl(selectedFile)
    }

    Flickable {
        id: scroll
        anchors.fill: parent
        contentWidth: width
        contentHeight: scrollWrap.implicitHeight + 18
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        T.ScrollBar.vertical: T.ScrollBar {}

        Item {
            id: scrollWrap
            width: scroll.width
            implicitHeight: contentCol.implicitHeight

            ColumnLayout {
                id: contentCol
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.top: parent.top
                anchors.topMargin: 8
                width: Math.min(1320, Math.max(320, parent.width - 32))
                spacing: 9

                readonly property bool sideBySide: width >= 974
                readonly property bool stackBudgets: width < 800

                // 顶栏卡片：标题 + 状态 + 停音/急停 + 三段安全预算条
                PcCard {
                    theme: root.theme
                    padding: 0
                    contentSpacing: 0
                    Layout.fillWidth: true

                    cardContent: [
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: 16
                            Layout.rightMargin: 14
                            Layout.topMargin: 10
                            Layout.bottomMargin: 10
                            spacing: 8

                            Text {
                                text: "电机音频"
                                color: root.theme.titleText
                                font.pixelSize: 18
                                font.weight: Font.Bold
                            }

                            PcBadge {
                                theme: root.theme
                                text: root.viewModel.capabilityBadge
                            }

                            Text {
                                Layout.fillWidth: true
                                text: root.viewModel.readinessText
                                color: root.theme.mutedText
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }

                            PcButton {
                                objectName: "toneStop"
                                theme: root.theme
                                text: "停止发声"
                                enabled: root.viewModel.canStop
                                onClicked: root.viewModel.stopTone()
                            }

                            PcButton {
                                objectName: "toneEmergencyStop"
                                theme: root.theme
                                variant: "danger"
                                text: "急停"
                                enabled: root.viewModel.canEmergencyStop
                                onClicked: root.viewModel.requestEmergencyStop()
                            }
                        },

                        PcDivider { theme: root.theme; Layout.fillWidth: true },

                        // 安全预算条
                        Rectangle {
                            id: budgetStrip
                            objectName: "toneBudgets"
                            Accessible.name: "实时安全预算"
                            Layout.fillWidth: true
                            implicitHeight: budgetGrid.implicitHeight
                            color: root.theme.subtleBackground
                            bottomLeftRadius: 8
                            bottomRightRadius: 8

                            GridLayout {
                                id: budgetGrid
                                anchors.fill: parent
                                columns: contentCol.stackBudgets ? 1 : 3
                                columnSpacing: 0
                                rowSpacing: 0

                                // 单元 1：允许频段
                                Item {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    Layout.preferredWidth: contentCol.stackBudgets ? -1 : 1
                                    implicitHeight: bCol0.implicitHeight + 18
                                    ColumnLayout {
                                        id: bCol0
                                        anchors.fill: parent
                                        anchors.leftMargin: 16; anchors.rightMargin: 16
                                        anchors.topMargin: 9; anchors.bottomMargin: 9
                                        spacing: 6
                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 8
                                            Text { text: "允许频段"; color: root.theme.mutedText; font.pixelSize: 12 }
                                            Text { text: root.viewModel.bandValue; color: root.theme.headingText; font.family: "Consolas"; font.pixelSize: 15; font.weight: Font.Bold }
                                            Text { Layout.fillWidth: true; horizontalAlignment: Text.AlignRight; text: root.viewModel.bandContext; color: root.theme.mutedText; font.pixelSize: 12; elide: Text.ElideRight }
                                        }
                                        Text {
                                            Layout.fillWidth: true
                                            Layout.fillHeight: true
                                            Layout.minimumHeight: 16
                                            verticalAlignment: Text.AlignVCenter
                                            text: root.viewModel.bandHint
                                            color: root.theme.mutedText
                                            font.pixelSize: 12
                                            elide: Text.ElideRight
                                        }
                                    }
                                }

                                // 单元 2：总注入电压
                                Item {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    Layout.preferredWidth: contentCol.stackBudgets ? -1 : 1
                                    implicitHeight: bCol1.implicitHeight + 18
                                    Rectangle {
                                        visible: !contentCol.stackBudgets
                                        anchors.left: parent.left
                                        anchors.top: parent.top
                                        anchors.bottom: parent.bottom
                                        width: 1
                                        color: root.theme.panelLine
                                    }
                                    Rectangle {
                                        visible: contentCol.stackBudgets
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.top: parent.top
                                        height: 1
                                        color: root.theme.panelLine
                                    }
                                    ColumnLayout {
                                        id: bCol1
                                        anchors.fill: parent
                                        anchors.leftMargin: 16; anchors.rightMargin: 16
                                        anchors.topMargin: 9; anchors.bottomMargin: 9
                                        spacing: 6
                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 8
                                            Text { text: "总注入电压"; color: root.theme.mutedText; font.pixelSize: 12 }
                                            Text { text: root.viewModel.voltsValue; color: root.theme.headingText; font.family: "Consolas"; font.pixelSize: 15; font.weight: Font.Bold }
                                            Text { Layout.fillWidth: true; horizontalAlignment: Text.AlignRight; text: root.viewModel.voltsContext; color: root.theme.mutedText; font.pixelSize: 12; elide: Text.ElideRight }
                                        }
                                        Item {
                                            Layout.fillWidth: true
                                            Layout.fillHeight: true
                                            Layout.minimumHeight: 16
                                            PcProgressBar {
                                                theme: root.theme
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                anchors.verticalCenter: parent.verticalCenter
                                                implicitHeight: 5
                                                value: root.viewModel.voltsRatio
                                                level: root.viewModel.voltsLevel
                                            }
                                        }
                                    }
                                }

                                // 单元 3：估算电流纹波
                                Item {
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    Layout.preferredWidth: contentCol.stackBudgets ? -1 : 1
                                    implicitHeight: bCol2.implicitHeight + 18
                                    Rectangle {
                                        visible: !contentCol.stackBudgets
                                        anchors.left: parent.left
                                        anchors.top: parent.top
                                        anchors.bottom: parent.bottom
                                        width: 1
                                        color: root.theme.panelLine
                                    }
                                    Rectangle {
                                        visible: contentCol.stackBudgets
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.top: parent.top
                                        height: 1
                                        color: root.theme.panelLine
                                    }
                                    ColumnLayout {
                                        id: bCol2
                                        anchors.fill: parent
                                        anchors.leftMargin: 16; anchors.rightMargin: 16
                                        anchors.topMargin: 9; anchors.bottomMargin: 9
                                        spacing: 6
                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 8
                                            Text { text: "估算电流纹波"; color: root.theme.mutedText; font.pixelSize: 12 }
                                            Text { text: root.viewModel.rippleValue; color: root.theme.headingText; font.family: "Consolas"; font.pixelSize: 15; font.weight: Font.Bold }
                                            Text { Layout.fillWidth: true; horizontalAlignment: Text.AlignRight; text: root.viewModel.rippleContext; color: root.theme.mutedText; font.pixelSize: 12; elide: Text.ElideRight }
                                        }
                                        Item {
                                            Layout.fillWidth: true
                                            Layout.fillHeight: true
                                            Layout.minimumHeight: 16
                                            PcProgressBar {
                                                theme: root.theme
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                anchors.verticalCenter: parent.verticalCenter
                                                implicitHeight: 5
                                                value: root.viewModel.rippleRatio
                                                level: root.viewModel.rippleLevel
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    ]
                }

                // 状态警告横幅
                Rectangle {
                    visible: root.viewModel.bannerVisible
                    Layout.fillWidth: true
                    implicitHeight: bannerRow.implicitHeight + 8
                    radius: 6
                    color: root.viewModel.bannerDanger ? root.theme.statusDangerBg : root.theme.subtleBackground
                    border.width: 1
                    border.color: root.viewModel.bannerDanger ? root.theme.statusDangerBorder : root.theme.frameBorderColor

                    RowLayout {
                        id: bannerRow
                        anchors.fill: parent
                        anchors.leftMargin: 10; anchors.rightMargin: 8
                        anchors.topMargin: 4; anchors.bottomMargin: 4
                        spacing: 8

                        Text {
                            Layout.fillWidth: true
                            text: root.viewModel.bannerMessage
                            color: root.viewModel.bannerDanger ? root.theme.statusDangerInk : root.theme.mutedText
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                        }

                        PcButton {
                            objectName: "toneRecover"
                            visible: root.viewModel.recoverVisible
                            theme: root.theme
                            text: "恢复核对"
                            onClicked: root.viewModel.requestRecovery()
                        }
                    }
                }

                // 主工作区两列（窄屏自动上下堆叠）
                GridLayout {
                    id: mainGrid
                    Layout.fillWidth: true
                    columns: contentCol.sideBySide ? 2 : 1
                    columnSpacing: 12
                    rowSpacing: 10

                    // 左列：即时发声、音阶、4 通道状态
                    PcCard {
                        theme: root.theme
                        padding: 0
                        contentSpacing: 0
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Layout.preferredWidth: contentCol.sideBySide ? contentCol.width * 0.54 : contentCol.width

                        cardContent: [
                            // 分区 1：单音输入与即时命令预检
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.margins: 12
                                spacing: 7

                                RowLayout {
                                    Layout.fillWidth: true
                                    Text { text: "即时发声与 4 通道合成"; color: root.theme.headingText; font.pixelSize: 14; font.weight: Font.Bold }
                                    Text { Layout.fillWidth: true; horizontalAlignment: Text.AlignRight; text: "音阶与和弦沿用幅值和时长"; color: root.theme.mutedText; font.pixelSize: 12; elide: Text.ElideRight }
                                }

                                GridLayout {
                                    Layout.fillWidth: true
                                    columns: 5
                                    columnSpacing: 6
                                    rowSpacing: 3

                                    Text { text: "通道"; color: root.theme.mutedText; font.pixelSize: 12 }
                                    Text { text: "频率"; color: root.theme.mutedText; font.pixelSize: 12 }
                                    Text { text: "幅值"; color: root.theme.mutedText; font.pixelSize: 12 }
                                    Text { text: "时长"; color: root.theme.mutedText; font.pixelSize: 12 }
                                    Item {}

                                    PcComboBox {
                                        id: channelCombo
                                        objectName: "toneChannel"
                                        theme: root.theme
                                        Accessible.name: "音频通道"
                                        model: root.viewModel.channelOptions
                                        currentIndex: root.viewModel.selectedChannelIndex
                                        onActivated: function(idx: int): void { root.viewModel.selectedChannelIndex = idx }
                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                if (channelCombo.currentIndex !== root.viewModel.selectedChannelIndex)
                                                    channelCombo.currentIndex = root.viewModel.selectedChannelIndex
                                            }
                                        }
                                    }

                                    ToneNumberField {
                                        id: freqField
                                        objectName: "toneFrequency"
                                        Layout.fillWidth: true
                                        accessibleName: "音频频率"
                                        unitText: "Hz"
                                        text: root.viewModel.frequencyText
                                        invalid: root.viewModel.freqInvalid
                                        onTextEdited: function(t: string): void { root.viewModel.frequencyText = t }
                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                if (freqField.text !== root.viewModel.frequencyText)
                                                    freqField.text = root.viewModel.frequencyText
                                            }
                                        }
                                    }

                                    ToneNumberField {
                                        id: ampField
                                        objectName: "toneAmplitude"
                                        Layout.fillWidth: true
                                        accessibleName: "音频幅值"
                                        unitText: "V"
                                        text: root.viewModel.amplitudeText
                                        invalid: root.viewModel.ampInvalid
                                        onTextEdited: function(t: string): void { root.viewModel.amplitudeText = t }
                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                if (ampField.text !== root.viewModel.amplitudeText)
                                                    ampField.text = root.viewModel.amplitudeText
                                            }
                                        }
                                    }

                                    ToneNumberField {
                                        id: durField
                                        objectName: "toneDuration"
                                        Layout.fillWidth: true
                                        accessibleName: "音频时长"
                                        unitText: "ms"
                                        text: root.viewModel.durationText
                                        invalid: root.viewModel.durInvalid
                                        onTextEdited: function(t: string): void { root.viewModel.durationText = t }
                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                if (durField.text !== root.viewModel.durationText)
                                                    durField.text = root.viewModel.durationText
                                            }
                                        }
                                    }

                                    PcButton {
                                        objectName: "tonePlay"
                                        theme: root.theme
                                        variant: "primary"
                                        text: "播放单音"
                                        enabled: root.viewModel.canPlayTone
                                        onClicked: root.viewModel.playCustomTone()
                                    }
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    implicitHeight: valMsgRow.implicitHeight + 8
                                    radius: 6
                                    color: root.viewModel.validationInvalid ? root.theme.statusDangerBg : root.theme.subtleBackground
                                    border.width: 1
                                    border.color: root.viewModel.validationInvalid ? root.theme.statusDangerBorder : root.theme.frameBorderColor

                                    RowLayout {
                                        id: valMsgRow
                                        anchors.fill: parent
                                        anchors.leftMargin: 9; anchors.rightMargin: 9
                                        anchors.topMargin: 4; anchors.bottomMargin: 4
                                        spacing: 8

                                        Text {
                                            objectName: "toneValidation"
                                            Layout.fillWidth: true
                                            text: root.viewModel.validationText
                                            color: root.viewModel.validationInvalid ? root.theme.statusDangerInk : root.theme.mutedText
                                            font.pixelSize: 12
                                            wrapMode: Text.WordWrap
                                            property bool invalid: root.viewModel.validationInvalid
                                        }

                                        Rectangle {
                                            Layout.minimumWidth: 120
                                            implicitWidth: Math.max(120, previewCmdTxt.implicitWidth + 12)
                                            implicitHeight: previewCmdTxt.implicitHeight + 4
                                            radius: 4
                                            color: root.theme.subtleBackground
                                            border.width: 1
                                            border.color: root.theme.frameBorderColor
                                            Text {
                                                id: previewCmdTxt
                                                anchors.centerIn: parent
                                                text: root.viewModel.commandPreview
                                                color: root.theme.mutedText
                                                font.family: "Consolas"
                                                font.pixelSize: 11
                                            }
                                        }
                                    }
                                }
                            },

                            PcDivider { theme: root.theme; Layout.fillWidth: true },

                            // 分区 2：快捷音阶、工程频点与多音和弦
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.margins: 12
                                spacing: 7

                                GridLayout {
                                    Layout.fillWidth: true
                                    columns: contentCol.width < 700 ? 4 : 8
                                    columnSpacing: 5
                                    rowSpacing: 5

                                    Repeater {
                                        model: root.viewModel.scaleKeys
                                        delegate: PcButton {
                                            id: keyBtn
                                            required property var modelData
                                            objectName: "tonePreset" + keyBtn.modelData.hz
                                            theme: root.theme
                                            Layout.fillWidth: true
                                            implicitHeight: 40
                                            text: String(keyBtn.modelData.label)
                                            fontSize: 12
                                            activeState: Boolean(keyBtn.modelData.playing)
                                            enabled: root.viewModel.presetsEnabled
                                            onClicked: root.viewModel.playPresetFrequency(keyBtn.modelData.hz)
                                        }
                                    }
                                }

                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 10

                                    Row {
                                        spacing: 4
                                        Text { text: "工程频点"; color: root.theme.mutedText; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
                                        Repeater {
                                            model: root.viewModel.engPresets
                                            delegate: PcButton {
                                                id: engBtn
                                                required property var modelData
                                                objectName: "tonePreset" + engBtn.modelData.hz
                                                theme: root.theme
                                                variant: "miniSeg"
                                                text: String(engBtn.modelData.label)
                                                activeState: Boolean(engBtn.modelData.playing)
                                                enabled: root.viewModel.presetsEnabled
                                                onClicked: root.viewModel.playPresetFrequency(engBtn.modelData.hz)
                                            }
                                        }
                                    }

                                    Row {
                                        spacing: 4
                                        Text { text: "多音和弦"; color: root.theme.mutedText; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
                                        Repeater {
                                            model: root.viewModel.chords
                                            delegate: PcButton {
                                                id: chdBtn
                                                required property var modelData
                                                objectName: "toneChord" + chdBtn.modelData.index
                                                theme: root.theme
                                                variant: "miniSeg"
                                                text: String(chdBtn.modelData.name)
                                                activeState: Boolean(chdBtn.modelData.playing)
                                                property bool playing: Boolean(chdBtn.modelData.playing)
                                                enabled: root.viewModel.presetsEnabled
                                                onClicked: root.viewModel.playChord(chdBtn.modelData.index)
                                            }
                                        }
                                    }
                                }
                            },

                            PcDivider { theme: root.theme; Layout.fillWidth: true },

                            // 分区 3：4 通道活动监视网格
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.margins: 12
                                spacing: 7

                                RowLayout {
                                    Layout.fillWidth: true
                                    Text { text: "4 通道状态"; color: root.theme.headingText; font.pixelSize: 14; font.weight: Font.Bold }
                                    Text { Layout.fillWidth: true; horizontalAlignment: Text.AlignRight; text: root.viewModel.channelCountText; color: root.theme.mutedText; font.pixelSize: 12 }
                                }

                                GridLayout {
                                    Layout.fillWidth: true
                                    columns: contentCol.width < 700 ? 1 : 2
                                    columnSpacing: 6
                                    rowSpacing: 6

                                    Repeater {
                                        model: root.viewModel.channels
                                        delegate: Rectangle {
                                            id: chCard
                                            required property int index
                                            required property var modelData
                                            readonly property var prog: (root.viewModel.channelProgress && root.viewModel.channelProgress.length > index)
                                                                       ? root.viewModel.channelProgress[index]
                                                                       : ({ ratio: 0.0, secondsText: "—" })
                                            objectName: "toneChannel" + chCard.index
                                            Layout.fillWidth: true
                                            implicitHeight: chCol.implicitHeight + 11
                                            radius: 6
                                            color: Boolean(chCard.modelData.active) ? root.theme.statusWarningBg : root.theme.subtleBackground
                                            border.width: 1
                                            border.color: Boolean(chCard.modelData.active) ? root.theme.accent : root.theme.frameBorderColor

                                            ColumnLayout {
                                                id: chCol
                                                anchors.fill: parent
                                                anchors.leftMargin: 8; anchors.rightMargin: 8
                                                anchors.topMargin: 5; anchors.bottomMargin: 6
                                                spacing: 4

                                                RowLayout {
                                                    Layout.fillWidth: true
                                                    spacing: 5
                                                    Text {
                                                        text: String(chCard.modelData.title)
                                                        color: Boolean(chCard.modelData.active) ? root.theme.statusSuccessInk : root.theme.mutedText
                                                        font.pixelSize: 12
                                                    }
                                                    Text {
                                                        Layout.fillWidth: true
                                                        text: String(chCard.modelData.frequencyText)
                                                        color: root.theme.panelText
                                                        font.pixelSize: 13
                                                        font.weight: Font.Bold
                                                        elide: Text.ElideRight
                                                    }
                                                    PcButton {
                                                        objectName: "toneReplay" + chCard.index
                                                        theme: root.theme
                                                        variant: "miniSeg"
                                                        text: "重播"
                                                        enabled: Boolean(chCard.modelData.canReplay)
                                                        onClicked: root.viewModel.replayChannel(chCard.index)
                                                    }
                                                }

                                                RowLayout {
                                                    Layout.fillWidth: true
                                                    spacing: 6
                                                    Text {
                                                        text: String(chCard.modelData.detailText)
                                                        color: root.theme.mutedText
                                                        font.family: "Consolas"
                                                        font.pixelSize: 11
                                                    }
                                                    PcProgressBar {
                                                        theme: root.theme
                                                        Layout.fillWidth: true
                                                        implicitHeight: 4
                                                        value: Number(chCard.prog.ratio)
                                                        level: "accent"
                                                    }
                                                    Text {
                                                        Layout.minimumWidth: 45
                                                        horizontalAlignment: Text.AlignRight
                                                        text: String(chCard.prog.secondsText)
                                                        color: root.theme.mutedText
                                                        font.family: "Consolas"
                                                        font.pixelSize: 11
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }

                                Item { Layout.fillHeight: true }
                            }
                        ]
                    }

                    // 右列：长音频实时流 + 提示音序列
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Layout.preferredWidth: contentCol.sideBySide ? contentCol.width * 0.46 : contentCol.width
                        spacing: 10

                        // 实时长音频流卡片
                        PcCard {
                            theme: root.theme
                            padding: 12
                            Layout.fillWidth: true

                            cardContent: [
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Text { Layout.fillWidth: true; text: "实时长音频流"; color: root.theme.headingText; font.pixelSize: 14; font.weight: Font.Bold }
                                    Text { text: "IMA-ADPCM · PCM8/16 · q/d 轴"; color: root.theme.mutedText; font.pixelSize: 12 }
                                },

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    PcTextField {
                                        id: audioFileField
                                        objectName: "toneAudioFile"
                                        theme: root.theme
                                        Layout.fillWidth: true
                                        placeholderText: "选择 WAV / M4A / 音频文件..."
                                        accessibleName: "音频文件路径"
                                        fontFamily: "Consolas"
                                        fontSize: 13
                                        enabled: !root.viewModel.audioLocked
                                        text: root.viewModel.audioFilePath
                                        onTextEdited: function(t: string): void { root.viewModel.audioFilePath = t }
                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                if (audioFileField.text !== root.viewModel.audioFilePath)
                                                    audioFileField.text = root.viewModel.audioFilePath
                                            }
                                        }
                                    }
                                    PcButton {
                                        objectName: "toneAudioBrowse"
                                        theme: root.theme
                                        variant: "miniSeg"
                                        text: "选择"
                                        enabled: !root.viewModel.audioLocked
                                        onClicked: audioFileDialog.open()
                                    }
                                },

                                GridLayout {
                                    Layout.fillWidth: true
                                    columns: 3
                                    columnSpacing: 6
                                    rowSpacing: 3

                                    Text { text: "采样率"; color: root.theme.mutedText; font.pixelSize: 12 }
                                    Text { text: "编码"; color: root.theme.mutedText; font.pixelSize: 12 }
                                    Text { text: "轴"; color: root.theme.mutedText; font.pixelSize: 12 }

                                    PcComboBox {
                                        id: audioRateCombo
                                        objectName: "toneAudioRate"
                                        theme: root.theme
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 155
                                        fontSize: 13
                                        enabled: !root.viewModel.audioLocked
                                        model: root.viewModel.audioRateOptions
                                        currentIndex: root.viewModel.audioRateIndex
                                        invalid: root.viewModel.audioRateInvalid
                                        onActivated: function(idx: int): void { root.viewModel.audioRateIndex = idx }
                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                if (audioRateCombo.currentIndex !== root.viewModel.audioRateIndex)
                                                    audioRateCombo.currentIndex = root.viewModel.audioRateIndex
                                            }
                                        }
                                    }

                                    PcComboBox {
                                        id: audioCodecCombo
                                        objectName: "toneAudioCodec"
                                        theme: root.theme
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 120
                                        fontSize: 13
                                        enabled: !root.viewModel.audioLocked
                                        model: root.viewModel.audioCodecOptions
                                        currentIndex: root.viewModel.audioCodecIndex
                                        invalid: root.viewModel.audioCodecInvalid
                                        onActivated: function(idx: int): void { root.viewModel.audioCodecIndex = idx }
                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                if (audioCodecCombo.currentIndex !== root.viewModel.audioCodecIndex)
                                                    audioCodecCombo.currentIndex = root.viewModel.audioCodecIndex
                                            }
                                        }
                                    }

                                    PcComboBox {
                                        id: audioAxisCombo
                                        objectName: "toneAudioAxis"
                                        theme: root.theme
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 96
                                        fontSize: 13
                                        enabled: !root.viewModel.audioLocked
                                        model: root.viewModel.audioAxisOptions
                                        currentIndex: root.viewModel.audioAxisIndex
                                        onActivated: function(idx: int): void { root.viewModel.audioAxisIndex = idx }
                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                if (audioAxisCombo.currentIndex !== root.viewModel.audioAxisIndex)
                                                    audioAxisCombo.currentIndex = root.viewModel.audioAxisIndex
                                            }
                                        }
                                    }

                                    Text { text: "幅值"; color: root.theme.mutedText; font.pixelSize: 12 }
                                    Text { text: "最低频"; color: root.theme.mutedText; font.pixelSize: 12 }
                                    Item {}

                                    ToneNumberField {
                                        id: audioVoltsField
                                        objectName: "toneAudioVolts"
                                        Layout.fillWidth: true
                                        accessibleName: "音频流幅值"
                                        unitText: "V"
                                        enabled: !root.viewModel.audioLocked
                                        text: root.viewModel.audioVoltsText
                                        invalid: root.viewModel.audioVoltsInvalid
                                        onTextEdited: function(t: string): void { root.viewModel.audioVoltsText = t }
                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                if (audioVoltsField.text !== root.viewModel.audioVoltsText)
                                                    audioVoltsField.text = root.viewModel.audioVoltsText
                                            }
                                        }
                                    }

                                    ToneNumberField {
                                        id: audioMinHzField
                                        objectName: "toneAudioMinHz"
                                        Layout.fillWidth: true
                                        accessibleName: "音频流最低估计频率"
                                        unitText: "Hz"
                                        enabled: !root.viewModel.audioLocked
                                        text: root.viewModel.audioMinHzText
                                        invalid: root.viewModel.audioMinHzInvalid
                                        onTextEdited: function(t: string): void { root.viewModel.audioMinHzText = t }
                                        Connections {
                                            target: root.viewModel
                                            function onStateChanged(): void {
                                                if (audioMinHzField.text !== root.viewModel.audioMinHzText)
                                                    audioMinHzField.text = root.viewModel.audioMinHzText
                                            }
                                        }
                                    }

                                    PcButton {
                                        objectName: "toneAudioPlay"
                                        theme: root.theme
                                        Layout.fillWidth: true
                                        variant: "primary"
                                        text: root.viewModel.audioPlayText
                                        enabled: root.viewModel.canPlayAudio
                                        onClicked: root.viewModel.toggleAudioStream()
                                    }
                                },

                                Rectangle {
                                    Layout.fillWidth: true
                                    implicitHeight: streamTelCol.implicitHeight + 14
                                    radius: 6
                                    color: root.theme.subtleBackground
                                    border.width: 1
                                    border.color: root.theme.frameBorderColor

                                    ColumnLayout {
                                        id: streamTelCol
                                        anchors.fill: parent
                                        anchors.leftMargin: 10; anchors.rightMargin: 10
                                        anchors.topMargin: 7; anchors.bottomMargin: 7
                                        spacing: 4

                                        Text {
                                            objectName: "toneAudioValidation"
                                            Layout.fillWidth: true
                                            text: root.viewModel.audioValidationText
                                            color: root.viewModel.audioValidationInvalid ? root.theme.statusDangerInk : root.theme.mutedText
                                            font.pixelSize: 12
                                            wrapMode: Text.WordWrap
                                            property bool invalid: root.viewModel.audioValidationInvalid
                                        }

                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 6
                                            PcProgressBar {
                                                objectName: "toneAudioProgress"
                                                theme: root.theme
                                                Layout.fillWidth: true
                                                implicitHeight: 4
                                                value: root.viewModel.audioProgressRatio
                                                level: "accent"
                                            }
                                            Text {
                                                text: root.viewModel.audioTimeText
                                                color: root.theme.mutedText
                                                font.family: "Consolas"
                                                font.pixelSize: 11
                                            }
                                        }

                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 6
                                            PcProgressBar {
                                                objectName: "toneAudioBuffer"
                                                theme: root.theme
                                                Layout.fillWidth: true
                                                implicitHeight: 4
                                                value: root.viewModel.audioBufferRatio
                                                level: root.viewModel.audioBufferLevel
                                            }
                                            Text {
                                                objectName: "toneAudioTelemetry"
                                                text: root.viewModel.audioTelemetryText
                                                color: root.theme.mutedText
                                                font.family: "Consolas"
                                                font.pixelSize: 11
                                            }
                                        }
                                    }
                                }
                            ]
                        }

                        // 提示音序列卡片
                        PcCard {
                            theme: root.theme
                            padding: 12
                            Layout.fillWidth: true
                            Layout.fillHeight: true

                            cardContent: [
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Text { text: "提示音序列"; color: root.theme.headingText; font.pixelSize: 14; font.weight: Font.Bold }
                                    Text { Layout.fillWidth: true; horizontalAlignment: Text.AlignRight; text: "复用左侧幅值 · CH 0 顺序发声"; color: root.theme.mutedText; font.pixelSize: 12; elide: Text.ElideRight }
                                },

                                GridLayout {
                                    Layout.fillWidth: true
                                    columns: (!contentCol.sideBySide && contentCol.width < 700) ? 1 : 3
                                    columnSpacing: 7
                                    rowSpacing: 7

                                    Repeater {
                                        model: root.viewModel.melodies
                                        delegate: T.AbstractButton {
                                            id: melBtn
                                            required property var modelData
                                            objectName: "toneMelody-" + String(melBtn.modelData.id)
                                            Accessible.name: String(melBtn.modelData.name)
                                            Layout.fillWidth: true
                                            padding: 8
                                            implicitHeight: melContent.implicitHeight + 16
                                            enabled: Boolean(melBtn.modelData.enabled)
                                            hoverEnabled: true
                                            focusPolicy: Qt.StrongFocus
                                            onClicked: root.viewModel.playMelody(String(melBtn.modelData.id))

                                            background: Rectangle {
                                                radius: 6
                                                color: Boolean(melBtn.modelData.playing)
                                                       ? root.theme.statusWarningBg
                                                       : (melBtn.enabled ? root.theme.subtleBackground : root.theme.disabledSurface)
                                                border.width: melBtn.visualFocus ? 2 : 1
                                                border.color: Boolean(melBtn.modelData.playing) || melBtn.hovered
                                                              ? root.theme.accent
                                                              : (melBtn.enabled ? root.theme.frameBorderColor : root.theme.disabledLine)
                                            }

                                            contentItem: ColumnLayout {
                                                id: melContent
                                                spacing: 4

                                                RowLayout {
                                                    Layout.fillWidth: true
                                                    spacing: 4
                                                    Text {
                                                        Layout.fillWidth: true
                                                        text: String(melBtn.modelData.name)
                                                        color: root.theme.headingText
                                                        font.pixelSize: 13
                                                        font.weight: Font.Bold
                                                        elide: Text.ElideRight
                                                    }
                                                    Text {
                                                        text: String(melBtn.modelData.id)
                                                        color: root.theme.mutedText
                                                        font.family: "Consolas"
                                                        font.pixelSize: 11
                                                    }
                                                }

                                                Flow {
                                                    Layout.fillWidth: true
                                                    spacing: 3
                                                    Repeater {
                                                        model: melBtn.modelData.notes
                                                        delegate: Rectangle {
                                                            id: notePill
                                                            required property var modelData
                                                            implicitWidth: noteTxt.implicitWidth + 10
                                                            implicitHeight: noteTxt.implicitHeight + 3
                                                            radius: 4
                                                            color: Boolean(notePill.modelData.playing) ? root.theme.statusWarningBg : root.theme.subtleBackground
                                                            border.width: 1
                                                            border.color: Boolean(notePill.modelData.playing) ? root.theme.accent : root.theme.frameBorderColor
                                                            Text {
                                                                id: noteTxt
                                                                anchors.centerIn: parent
                                                                text: String(notePill.modelData.hz) + "Hz"
                                                                color: root.theme.mutedText
                                                                font.family: "Consolas"
                                                                font.pixelSize: 11
                                                            }
                                                        }
                                                    }
                                                }

                                                Text {
                                                    Layout.fillWidth: true
                                                    text: String(melBtn.modelData.checkText)
                                                    color: Boolean(melBtn.modelData.checkInvalid) ? root.theme.statusDangerInk : root.theme.mutedText
                                                    font.pixelSize: 12
                                                    wrapMode: Text.WordWrap
                                                }
                                            }
                                        }
                                    }
                                },

                                Item { Layout.fillHeight: true },

                                Rectangle {
                                    Layout.fillWidth: true
                                    implicitHeight: footCol.implicitHeight + 12
                                    radius: 6
                                    color: root.theme.subtleBackground
                                    border.width: 1
                                    border.color: root.theme.frameBorderColor

                                    ColumnLayout {
                                        id: footCol
                                        anchors.fill: parent
                                        anchors.leftMargin: 10; anchors.rightMargin: 10
                                        anchors.topMargin: 6; anchors.bottomMargin: 6
                                        spacing: 4

                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 10
                                            Text { text: "轴映射"; color: root.theme.mutedText; font.pixelSize: 12 }
                                            Text { text: root.viewModel.axisStateText; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 11 }
                                            Item { Layout.fillWidth: true }
                                            Text { text: "最近指令"; color: root.theme.mutedText; font.pixelSize: 12 }
                                            Text {
                                                objectName: "toneLastCommand"
                                                text: root.viewModel.lastCommandText
                                                color: root.theme.mutedText
                                                font.family: "Consolas"
                                                font.pixelSize: 11
                                            }
                                        }

                                        Text {
                                            objectName: "toneFeedback"
                                            visible: root.viewModel.feedbackText.length > 0
                                            Layout.fillWidth: true
                                            text: root.viewModel.feedbackText
                                            color: root.viewModel.feedbackInvalid ? root.theme.statusDangerInk : root.theme.mutedText
                                            font.pixelSize: 12
                                            wrapMode: Text.WordWrap
                                        }
                                    }
                                }
                            ]
                        }
                    }
                }
            }
        }
    }
}
