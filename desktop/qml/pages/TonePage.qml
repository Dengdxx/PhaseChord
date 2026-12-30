pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

// 音频页：左边看预算、定参数、点音阶，右边是通道、提示音和长音频流。
Item {
    id: root
    objectName: "tonePage"
    property ThemeManager theme: PcTheme
    required property ToneViewModel viewModel

    readonly property bool narrow: width > 0 && width < 900

    Component.onCompleted: {
        if (viewModel) viewModel.setActive(visible)
    }

    onVisibleChanged: {
        if (viewModel) viewModel.setActive(visible)
    }

    component Caption: Text {
        color: root.theme.mutedText
        font.pixelSize: 13
        elide: Text.ElideRight
    }

    component SideTitle: Text {
        Layout.fillWidth: true
        color: root.theme.headingText
        font.pixelSize: 15
        font.weight: Font.Bold
    }

    component NumberField: ColumnLayout {
        id: numberField
        property string label: ""
        property string value: ""
        property bool invalid: false
        property alias fieldName: input.objectName
        signal edited(string text)

        spacing: 5
        Caption { Layout.fillWidth: true; text: numberField.label }
        PcTextField {
            id: input
            Layout.fillWidth: true
            implicitWidth: 104
            implicitHeight: 32
            fontFamily: "Consolas"
            horizontalAlignment: TextInput.AlignRight
            invalid: numberField.invalid
            accessibleName: numberField.label
            onTextEdited: function(text: string): void { numberField.edited(text) }
            Binding on text { value: numberField.value }
        }
    }

    component ChoiceField: ColumnLayout {
        id: choiceField
        property string label: ""
        property string hint: ""
        property alias options: choice.model
        property int current: 0
        property alias invalid: choice.invalid
        property alias fieldName: choice.objectName
        signal picked(int index)

        spacing: 5
        Caption { Layout.fillWidth: true; text: choiceField.label }
        PcComboBox {
            id: choice
            Layout.fillWidth: true
            implicitWidth: 104
            implicitHeight: 32
            Accessible.name: choiceField.label
            T.ToolTip.visible: hovered && choiceField.hint.length > 0
            T.ToolTip.delay: 450
            T.ToolTip.text: choiceField.hint
            onActivated: function(index: int): void { choiceField.picked(index) }
            Binding on currentIndex { value: choiceField.current }
        }
    }

    component Budget: ColumnLayout {
        id: budget
        property string name: ""
        property string rule: ""
        property string value: ""
        property string hint: ""
        property real ratio: 0
        property string level: "ok"

        Layout.fillWidth: true
        Layout.preferredWidth: 1
        Layout.minimumWidth: 200
        spacing: 5
        T.ToolTip.visible: budgetHover.hovered && hint.length > 0
        T.ToolTip.delay: 450
        T.ToolTip.text: hint
        HoverHandler { id: budgetHover }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Caption { Layout.fillWidth: true; text: budget.name }
            Caption { text: budget.rule }
        }
        Text {
            text: budget.value
            color: root.theme.headingText
            font.family: "Consolas"
            font.pixelSize: 18
            font.weight: Font.DemiBold
        }
        PcProgressBar {
            Layout.fillWidth: true
            implicitHeight: 4
            value: budget.ratio
            level: budget.level === "ok" ? "accent" : budget.level
        }
    }

    // 键长与波长成正比：低音长、高音短。
    component ScaleKey: T.AbstractButton {
        id: scaleKey
        required property int index
        readonly property var preset: root.viewModel.scaleKeys[index]
        readonly property bool playing: Boolean(preset.playing)

        objectName: "tonePreset" + preset.hz
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        Layout.preferredHeight: Math.round(keyRow.height * root.viewModel.scaleKeys[0].hz / preset.hz)
        Layout.alignment: Qt.AlignBottom
        enabled: root.viewModel.presetsEnabled
        focusPolicy: Qt.StrongFocus
        hoverEnabled: true
        Accessible.name: String(preset.note) + " " + String(preset.label)
        onClicked: root.viewModel.playPresetFrequency(preset.hz)

        background: Rectangle {
            radius: 5
            color: scaleKey.playing ? root.theme.primary
                 : !scaleKey.enabled ? root.theme.disabledSurface
                 : scaleKey.down ? root.theme.controlPressed
                 : scaleKey.hovered ? root.theme.controlHover : root.theme.subtleBackground
            border.width: scaleKey.visualFocus ? 2 : 1
            border.color: scaleKey.visualFocus ? root.theme.focusColor
                        : scaleKey.playing ? root.theme.primary
                        : !scaleKey.enabled ? root.theme.disabledLine
                        : scaleKey.hovered ? root.theme.controlHoverLine : root.theme.controlLine
        }
        contentItem: Item {
            Column {
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 8
                spacing: 2
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: String(scaleKey.preset.note)
                    color: keyHz.color
                    font.pixelSize: root.narrow ? 14 : 17
                    font.weight: Font.Bold
                }
                Text {
                    id: keyHz
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: scaleKey.width >= 52
                    text: String(scaleKey.preset.label)
                    color: scaleKey.playing ? root.theme.onPrimary
                         : scaleKey.enabled ? root.theme.controlText : root.theme.disabledText
                    font.family: "Consolas"
                    font.pixelSize: 12
                }
            }
        }
    }

    NativeFileDialog {
        id: audioFileDialog
        title: "选择音频文件"
        nameFilters: ["音频文件 (*.wav *.m4a *.mp3 *.flac *.ogg)", "所有文件 (*)"]
        onAccepted: root.viewModel.setAudioFileUrl(selectedFile)
    }

    Flickable {
        id: scroll
        anchors.fill: parent
        anchors.margins: 12
        contentWidth: width
        contentHeight: Math.max(height, page.implicitHeight)
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        T.ScrollBar.vertical: T.ScrollBar {}

        GridLayout {
            id: page
            width: scroll.width
            height: scroll.contentHeight
            columns: root.narrow ? 1 : 2
            columnSpacing: 12
            rowSpacing: 12

            PcCard {
                padding: 20
                contentSpacing: 18
                Layout.fillWidth: true
                Layout.fillHeight: !root.narrow
                Layout.alignment: Qt.AlignTop

                cardContent: [
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 16
                        Text {
                            text: "电机音频"
                            color: root.theme.titleText
                            font.pixelSize: 20
                            font.weight: Font.Bold
                        }
                        Text {
                            objectName: "toneNote"
                            Layout.fillWidth: true
                            text: root.viewModel.noteText
                            color: root.viewModel.noteTone === "danger" ? root.theme.statusDangerInk
                                 : root.viewModel.noteTone === "warn" ? root.theme.statusWarningInk : root.theme.mutedText
                            font.pixelSize: 14
                            wrapMode: Text.WordWrap
                        }
                        PcButton {
                            objectName: "toneStop"
                            text: "停止发声"
                            enabled: root.viewModel.canStop
                            onClicked: root.viewModel.stopTone()
                        }
                    },

                    Rectangle {
                        objectName: "toneBudgets"
                        Accessible.name: "安全预算"
                        Layout.fillWidth: true
                        implicitHeight: budgets.implicitHeight + 28
                        radius: 6
                        color: root.theme.subtleBackground

                        GridLayout {
                            id: budgets
                            anchors.fill: parent
                            anchors.margins: 14
                            anchors.leftMargin: 18
                            anchors.rightMargin: 18
                            columns: width < 640 ? 1 : 3
                            columnSpacing: 28
                            rowSpacing: 14

                            Budget {
                                name: "允许频段"
                                rule: root.viewModel.bandContext
                                value: root.viewModel.bandValue
                                hint: root.viewModel.bandHint
                            }
                            Budget {
                                name: root.viewModel.voltsName
                                rule: root.viewModel.voltsContext
                                value: root.viewModel.voltsValue
                                ratio: root.viewModel.voltsRatio
                                level: root.viewModel.voltsLevel
                            }
                            Budget {
                                name: root.viewModel.rippleName
                                rule: root.viewModel.rippleContext
                                value: root.viewModel.rippleValue
                                ratio: root.viewModel.rippleRatio
                                level: root.viewModel.rippleLevel
                            }
                        }
                    },

                    // 幅值、时长和通道对音阶、频点和单音都生效，频率只用于单音，所以分在两头。
                    Flow {
                        id: customRow
                        Layout.fillWidth: true
                        spacing: 18

                        NumberField {
                            fieldName: "toneAmplitude"
                            width: 96
                            label: "幅值 / V"
                            value: root.viewModel.amplitudeText
                            invalid: root.viewModel.ampInvalid
                            onEdited: function(text: string): void { root.viewModel.amplitudeText = text }
                        }
                        NumberField {
                            fieldName: "toneDuration"
                            width: 96
                            label: "时长 / ms"
                            value: root.viewModel.durationText
                            invalid: root.viewModel.durInvalid
                            onEdited: function(text: string): void { root.viewModel.durationText = text }
                        }
                        ChoiceField {
                            id: channelField
                            fieldName: "toneChannel"
                            width: 96
                            label: "通道"
                            options: root.viewModel.channelOptions
                            current: root.viewModel.selectedChannelIndex
                            onPicked: function(index: int): void { root.viewModel.selectedChannelIndex = index }
                        }
                        Item {
                            width: Math.max(0, customRow.width - 3 * 96 - singleTone.width - 4 * customRow.spacing)
                            height: 1
                            visible: width > 0
                        }
                        RowLayout {
                            id: singleTone
                            spacing: 14
                            NumberField {
                                fieldName: "toneFrequency"
                                Layout.preferredWidth: 104
                                label: "自定频率 / Hz"
                                value: root.viewModel.frequencyText
                                invalid: root.viewModel.freqInvalid
                                onEdited: function(text: string): void { root.viewModel.frequencyText = text }
                            }
                            PcButton {
                                objectName: "tonePlay"
                                Layout.alignment: Qt.AlignBottom
                                variant: "primary"
                                text: "播放单音"
                                enabled: root.viewModel.canPlayTone
                                tooltipText: root.viewModel.commandHint
                                onClicked: root.viewModel.playCustomTone()
                            }
                        }
                    },

                    RowLayout {
                        id: keyRow
                        Layout.fillWidth: true
                        Layout.fillHeight: !root.narrow
                        Layout.preferredHeight: 220
                        Layout.minimumHeight: 160
                        Layout.maximumHeight: 420
                        spacing: 6
                        Accessible.name: "音阶，键越长音越低"

                        Repeater {
                            model: root.viewModel.scaleKeys.length
                            delegate: ScaleKey {}
                        }
                    },

                    Flow {
                        Layout.fillWidth: true
                        spacing: 20

                        Row {
                            spacing: 8
                            Caption { anchors.verticalCenter: parent.verticalCenter; text: "工程频点" }
                            Repeater {
                                model: root.viewModel.engPresets.length
                                delegate: PcButton {
                                    id: engButton
                                    required property int index
                                    readonly property var preset: root.viewModel.engPresets[index]
                                    objectName: "tonePreset" + preset.hz
                                    implicitHeight: 30
                                    variant: Boolean(preset.playing) ? "primary" : "secondary"
                                    text: String(preset.label)
                                    enabled: root.viewModel.presetsEnabled
                                    onClicked: root.viewModel.playPresetFrequency(engButton.preset.hz)
                                }
                            }
                        }
                        Row {
                            spacing: 8
                            Caption { anchors.verticalCenter: parent.verticalCenter; text: "和弦" }
                            Repeater {
                                model: root.viewModel.chords.length
                                delegate: PcButton {
                                    id: chordButton
                                    required property int index
                                    readonly property var chord: root.viewModel.chords[index]
                                    objectName: "toneChord" + index
                                    implicitHeight: 30
                                    variant: Boolean(chord.playing) ? "primary" : "secondary"
                                    text: String(chord.name)
                                    enabled: root.viewModel.presetsEnabled
                                    onClicked: root.viewModel.playChord(chordButton.index)
                                }
                            }
                        }
                    },

                    Item { Layout.fillHeight: true; Layout.maximumHeight: root.narrow ? 0 : -1 }
                ]
            }

            ColumnLayout {
                Layout.fillWidth: root.narrow
                Layout.preferredWidth: root.narrow ? -1 : Math.max(320, Math.min(380, root.width * 0.29))
                Layout.fillHeight: !root.narrow
                Layout.alignment: Qt.AlignTop
                spacing: 12

                PcCard {
                    padding: 16
                    contentSpacing: 8
                    Layout.fillWidth: true
                    cardContent: [
                        RowLayout {
                            Layout.fillWidth: true
                            SideTitle { text: "4 个通道" }
                            Caption { text: root.viewModel.channelCountText }
                        },
                        Repeater {
                            model: root.viewModel.channels.length
                            delegate: GridLayout {
                                id: channelRow
                                required property int index
                                readonly property var channel: root.viewModel.channels[index]
                                readonly property var progress: root.viewModel.channelProgress[index]
                                readonly property bool active: Boolean(channel.active)
                                objectName: "toneChannel" + index
                                Layout.fillWidth: true
                                columns: 4
                                columnSpacing: 10
                                rowSpacing: 4

                                Caption { Layout.preferredWidth: 38; text: "CH " + channelRow.index }
                                Text {
                                    Layout.fillWidth: true
                                    text: String(channelRow.channel.text)
                                    color: channelRow.active ? root.theme.accentPanelText : root.theme.panelText
                                    font.pixelSize: 14
                                    font.weight: channelRow.active ? Font.Bold : Font.Normal
                                    elide: Text.ElideRight
                                }
                                Caption { font.family: "Consolas"; text: String(channelRow.progress.secondsText) }
                                PcButton {
                                    objectName: "toneReplay" + channelRow.index
                                    implicitWidth: 52
                                    implicitHeight: 26
                                    fontSize: 13
                                    text: "重播"
                                    enabled: Boolean(channelRow.channel.canReplay)
                                    onClicked: root.viewModel.replayChannel(channelRow.index)
                                }
                                // 这个通道占了多少纹波，合计值在左边的预算里。写在通道号下方的空位，不撑高这一行。
                                Caption {
                                    Layout.preferredWidth: 38
                                    Layout.preferredHeight: 4
                                    verticalAlignment: Text.AlignVCenter
                                    font.pixelSize: 11
                                    text: String(channelRow.channel.ripple)
                                }
                                PcProgressBar {
                                    Layout.columnSpan: 3
                                    Layout.fillWidth: true
                                    implicitHeight: 4
                                    value: Number(channelRow.progress.ratio)
                                }
                            }
                        }
                    ]
                }

                PcCard {
                    padding: 16
                    contentSpacing: 0
                    Layout.fillWidth: true
                    cardContent: [
                        SideTitle { bottomPadding: 8; text: "内置提示音" },
                        Repeater {
                            model: root.viewModel.melodies.length
                            delegate: ColumnLayout {
                                id: melodyRow
                                required property int index
                                readonly property var melody: root.viewModel.melodies[index]
                                Layout.fillWidth: true
                                spacing: 0

                                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: root.theme.rowLine }
                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.minimumHeight: 46
                                    spacing: 14
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 1
                                        Text {
                                            text: String(melodyRow.melody.name)
                                            color: root.theme.panelText
                                            font.pixelSize: 14
                                        }
                                        Caption {
                                            Layout.fillWidth: true
                                            text: String(melodyRow.melody.text)
                                            color: Boolean(melodyRow.melody.invalid) ? root.theme.statusDangerInk : root.theme.mutedText
                                            wrapMode: Text.WordWrap
                                            elide: Text.ElideNone
                                        }
                                    }
                                    // 音高走势：横向是时间，越高音越高。
                                    Item {
                                        implicitWidth: 80
                                        implicitHeight: 32
                                        Repeater {
                                            model: melodyRow.melody.notes
                                            delegate: Rectangle {
                                                id: noteBar
                                                required property var modelData
                                                x: noteBar.modelData.startMs / 600 * parent.width
                                                y: 26 - (noteBar.modelData.hz - 600) / 1000 * 24
                                                width: noteBar.modelData.durationMs / 600 * parent.width - 2
                                                height: 4
                                                color: Boolean(noteBar.modelData.playing) ? root.theme.primary : root.theme.mutedText
                                            }
                                        }
                                    }
                                    PcButton {
                                        objectName: "toneMelody-" + melodyRow.melody.id
                                        implicitWidth: 52
                                        implicitHeight: 30
                                        text: "播放"
                                        Accessible.name: "播放" + melodyRow.melody.name
                                        enabled: Boolean(melodyRow.melody.enabled)
                                        onClicked: root.viewModel.playMelody(String(melodyRow.melody.id))
                                    }
                                }
                            }
                        }
                    ]
                }

                PcCard {
                    objectName: "toneStream"
                    padding: 16
                    contentSpacing: 8
                    Layout.fillWidth: true
                    Layout.fillHeight: !root.narrow

                    readonly property bool chosen: root.viewModel.audioFileName.length > 0

                    id: streamCard
                    cardContent: [
                        SideTitle { text: "长音频流" },

                        Text {
                            visible: !streamCard.chosen || !root.viewModel.audioSupported
                            Layout.fillWidth: true
                            text: root.viewModel.audioSupported
                                  ? "播放 WAV 或 M4A 文件，只支持 USB 串口连接。"
                                  : "播放 WAV 或 M4A 文件，只支持 USB 串口连接，CAN 连接用不了。"
                            color: root.theme.panelText
                            font.pixelSize: 14
                            wrapMode: Text.WordWrap
                        },

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Text {
                                visible: streamCard.chosen && root.viewModel.audioSupported
                                objectName: "toneAudioFile"
                                Layout.fillWidth: true
                                text: root.viewModel.audioFileName
                                color: root.theme.panelText
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                                elide: Text.ElideMiddle
                            }
                            Caption {
                                visible: root.viewModel.audioActive
                                font.family: "Consolas"
                                text: root.viewModel.audioTimeText
                            }
                            PcButton {
                                objectName: "toneAudioBrowse"
                                implicitHeight: 28
                                visible: root.viewModel.audioSupported
                                text: streamCard.chosen ? "换文件" : "选择文件…"
                                enabled: !root.viewModel.audioLocked
                                onClicked: audioFileDialog.open()
                            }
                            PcButton {
                                objectName: "toneAudioDevice"
                                visible: !root.viewModel.audioSupported
                                text: "换成串口连接"
                                onClicked: root.viewModel.deviceRequested()
                            }
                        },

                        // 采样率和编码的选项文字长，单独占一行，免得被截断。
                        RowLayout {
                            visible: streamCard.chosen && root.viewModel.audioSupported
                            enabled: !root.viewModel.audioLocked
                            Layout.fillWidth: true
                            spacing: 10

                            ChoiceField {
                                fieldName: "toneAudioRate"
                                Layout.fillWidth: true
                                label: "采样率"
                                hint: "跟随 PWM 时按 1:1 直出，没有插值衰减，但占用的串口带宽最高。"
                                options: root.viewModel.audioRateOptions
                                current: root.viewModel.audioRateIndex
                                invalid: root.viewModel.audioRateInvalid
                                onPicked: function(index: int): void { root.viewModel.audioRateIndex = index }
                            }
                            ChoiceField {
                                fieldName: "toneAudioCodec"
                                Layout.fillWidth: false
                                Layout.preferredWidth: 122
                                label: "编码"
                                hint: "IMA-ADPCM 最省带宽；PCM-8 带噪声整形；PCM-16 无损，占用带宽最高。"
                                options: root.viewModel.audioCodecOptions
                                current: root.viewModel.audioCodecIndex
                                invalid: root.viewModel.audioCodecInvalid
                                onPicked: function(index: int): void { root.viewModel.audioCodecIndex = index }
                            }
                        },
                        RowLayout {
                            visible: streamCard.chosen && root.viewModel.audioSupported
                            enabled: !root.viewModel.audioLocked
                            Layout.fillWidth: true
                            uniformCellSizes: true
                            spacing: 10

                            ChoiceField {
                                fieldName: "toneAudioAxis"
                                Layout.fillWidth: true
                                label: "注入轴"
                                hint: "q 轴沿力矩方向；d 轴沿磁链方向，静止时振动更小。"
                                options: root.viewModel.audioAxisOptions
                                current: root.viewModel.audioAxisIndex
                                onPicked: function(index: int): void { root.viewModel.audioAxisIndex = index }
                            }
                            NumberField {
                                fieldName: "toneAudioVolts"
                                Layout.fillWidth: true
                                label: "幅值 / V"
                                value: root.viewModel.audioVoltsText
                                invalid: root.viewModel.audioVoltsInvalid
                                onEdited: function(text: string): void { root.viewModel.audioVoltsText = text }
                            }
                            NumberField {
                                fieldName: "toneAudioMinHz"
                                Layout.fillWidth: true
                                label: "最低频率 / Hz"
                                value: root.viewModel.audioMinHzText
                                invalid: root.viewModel.audioMinHzInvalid
                                onEdited: function(text: string): void { root.viewModel.audioMinHzText = text }
                            }
                        },

                        RowLayout {
                            visible: streamCard.chosen && root.viewModel.audioSupported
                            Layout.fillWidth: true
                            spacing: 10
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 6
                                Text {
                                    objectName: "toneAudioValidation"
                                    Layout.fillWidth: true
                                    text: root.viewModel.audioValidationText
                                    color: root.viewModel.audioValidationInvalid ? root.theme.statusDangerInk : root.theme.panelText
                                    font.pixelSize: 13
                                    wrapMode: Text.WordWrap
                                }
                                PcProgressBar {
                                    objectName: "toneAudioProgress"
                                    visible: root.viewModel.audioActive
                                    Layout.fillWidth: true
                                    implicitHeight: 4
                                    value: root.viewModel.audioProgressRatio
                                }
                            }
                            PcButton {
                                objectName: "toneAudioPlay"
                                variant: root.viewModel.audioLocked ? "secondary" : "primary"
                                text: root.viewModel.audioPlayText
                                enabled: root.viewModel.canPlayAudio
                                onClicked: root.viewModel.toggleAudioStream()
                            }
                        },

                        RowLayout {
                            visible: root.viewModel.audioActive
                            Layout.fillWidth: true
                            spacing: 8
                            Caption {
                                objectName: "toneAudioTelemetry"
                                text: root.viewModel.audioTelemetryText
                            }
                            PcProgressBar {
                                objectName: "toneAudioBuffer"
                                Layout.fillWidth: true
                                Layout.minimumWidth: 24
                                implicitHeight: 4
                                value: root.viewModel.audioBufferRatio
                            }
                        },
                        Item { Layout.fillHeight: true }
                    ]
                }
            }
        }
    }
}
