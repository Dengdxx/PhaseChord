pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

// 标定页：左边是全部步骤和进度，右边只放当前这一步要确认、要改和要看的内容。
Item {
    id: root
    objectName: "guideCalibrationPanel"
    property ThemeManager theme: PcTheme
    required property GuideCalibrationViewModel viewModel

    readonly property bool narrow: width > 0 && width < 680
    readonly property bool stepShown: viewModel.tailStep === GuideCalibrationViewModel.NoTail
    readonly property bool finished: stepShown && viewModel.nextStepIndex >= 0
                                     || stepShown && viewModel.readyText === "已完成"
                                     || stepShown && viewModel.readyText === "建议复测"
    // 已完成的步骤先给结果和去处，用户明确要重跑时才展开执行条件。
    property bool redoing: false
    readonly property int step: viewModel.selectedIndex
    onStepChanged: redoing = false

    Connections {
        target: root.viewModel
        function onStateChanged(): void {
            if (root.viewModel.cancelVisible) root.redoing = false
        }
    }

    // 上下排时步骤详情在目录下面，选中后滚过去，不然点了像没反应。
    function revealStep(): void {
        const view = scroll.contentItem as Flickable
        if (narrow) view.contentY = Math.max(0, Math.min(stepCard.y, view.contentHeight - view.height))
    }

    function toneInk(tone: string): color {
        switch (tone) {
        case "ok": return root.theme.statusSuccessInk
        case "warn": return root.theme.statusWarningInk
        case "danger": return root.theme.statusDangerInk
        }
        return root.theme.mutedText
    }

    component StepEntry: T.AbstractButton {
        id: entry
        property string mark: ""
        property string summary: ""
        property bool done: false
        property bool attention: false
        // 结果已经失效，必须重跑；只是建议复测的用 attention。
        property bool failed: false
        property bool selected: false
        readonly property color markInk: failed ? root.theme.statusDangerInk
                                       : attention ? root.theme.statusWarningInk
                                       : done ? root.theme.statusSuccessInk : root.theme.mutedText

        Layout.fillWidth: true
        implicitHeight: 43
        leftPadding: 8
        rightPadding: 10
        focusPolicy: Qt.StrongFocus
        hoverEnabled: true
        Accessible.name: text + "，" + summary

        background: Rectangle {
            radius: 5
            color: entry.selected ? root.theme.selectionBackground
                 : (entry.hovered && entry.enabled ? root.theme.controlHover : "transparent")
            border.width: entry.visualFocus ? 2 : 0
            border.color: root.theme.focusColor
        }

        contentItem: RowLayout {
            spacing: 10

            Rectangle {
                implicitWidth: 22
                implicitHeight: 22
                radius: 11
                color: entry.done ? entry.markInk : "transparent"
                border.width: entry.done ? 0 : 1
                border.color: entry.markInk

                Text {
                    anchors.centerIn: parent
                    text: entry.mark
                    color: entry.done ? root.theme.surface
                         : (entry.failed || entry.attention ? entry.markInk : root.theme.panelText)
                    font.family: "Consolas"
                    font.pixelSize: 12
                    font.weight: Font.Bold
                }
            }

            Text {
                Layout.fillWidth: true
                text: entry.text
                color: root.theme.headingText
                font.pixelSize: 14
                font.weight: entry.selected ? Font.Bold : Font.Normal
                elide: Text.ElideRight
            }

            Text {
                Layout.maximumWidth: 130
                text: entry.summary
                color: entry.failed || entry.attention ? entry.markInk : root.theme.mutedText
                font.pixelSize: 13
                elide: Text.ElideRight
            }
        }
    }

    component BodyText: Text {
        Layout.fillWidth: true
        color: root.theme.panelText
        font.pixelSize: 14
        lineHeight: 1.25
        wrapMode: Text.WordWrap
    }

    // 左侧带色条的说明：绿色讲这一步自己怎么隔离，提醒色讲会牵连哪些步骤。
    component SideNote: RowLayout {
        id: note
        property string title: ""
        property string body: ""
        property color ink: root.theme.panelText
        Layout.fillWidth: true
        Layout.fillHeight: false
        Layout.alignment: Qt.AlignTop
        spacing: 10
        Rectangle {
            Layout.fillHeight: true
            implicitWidth: 3
            radius: 1.5
            color: note.ink
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 3
            Text {
                text: note.title
                color: note.ink
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }
            BodyText { text: note.body }
        }
    }

    T.ScrollView {
        id: scroll
        anchors.fill: parent
        contentWidth: availableWidth

        GridLayout {
            width: scroll.availableWidth
            height: Math.max(implicitHeight, scroll.availableHeight)
            columns: root.narrow ? 1 : 2
            columnSpacing: 12
            rowSpacing: 12

            // ── 步骤目录 ──────────────────────────────────────────────────
            PcCard {
                Layout.fillWidth: root.narrow
                Layout.fillHeight: !root.narrow
                Layout.preferredWidth: root.narrow ? -1 : Math.max(272, Math.min(344, root.width * 0.34))
                padding: 8

                cardContent: ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 0

                    Repeater {
                        model: root.viewModel.itemsModel

                        delegate: ColumnLayout {
                            id: itemEntry
                            required property var modelData
                            readonly property string dotTone: String(modelData.dotTone)
                            Layout.fillWidth: true
                            spacing: 0

                            RowLayout {
                                visible: Boolean(itemEntry.modelData.showGroupHeader)
                                Layout.fillWidth: true
                                Layout.leftMargin: 8
                                Layout.rightMargin: 10
                                Layout.topMargin: 10
                                Layout.bottomMargin: 4

                                Text {
                                    Layout.fillWidth: true
                                    text: String(itemEntry.modelData.group)
                                    color: root.theme.headingText
                                    font.pixelSize: 14
                                    font.weight: Font.DemiBold
                                }
                                Text {
                                    text: String(itemEntry.modelData.fixtureLabel)
                                    color: itemEntry.modelData.fixtureTone === "lock" ? root.theme.statusWarningInk
                                                                                       : root.theme.mutedText
                                    font.pixelSize: 13
                                }
                            }

                            StepEntry {
                                objectName: "calibration-" + String(itemEntry.modelData.action)
                                text: String(itemEntry.modelData.title)
                                mark: String(itemEntry.modelData.stepNum)
                                summary: String(itemEntry.modelData.summary)
                                done: itemEntry.dotTone === "done" || itemEntry.dotTone === "stale"
                                attention: itemEntry.dotTone === "stale" || itemEntry.dotTone === "partial"
                                failed: itemEntry.dotTone === "invalidated"
                                selected: root.stepShown && Number(itemEntry.modelData.index) === root.viewModel.selectedIndex
                                enabled: root.viewModel.itemsEnabled
                                onClicked: {
                                    root.redoing = false
                                    root.viewModel.selectItem(Number(itemEntry.modelData.index))
                                    root.revealStep()
                                }
                            }
                        }
                    }

                    Text {
                        Layout.leftMargin: 8
                        Layout.topMargin: 10
                        Layout.bottomMargin: 4
                        text: "收尾"
                        color: root.theme.headingText
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                    }

                    Repeater {
                        model: root.viewModel.tailItems
                        delegate: StepEntry {
                            required property var modelData
                            objectName: "calibrationTail" + modelData.step
                            text: modelData.title
                            mark: modelData.mark
                            summary: modelData.summary
                            done: modelData.done
                            attention: modelData.warn
                            selected: root.viewModel.tailStep === modelData.step
                            enabled: root.viewModel.itemsEnabled
                            onClicked: {
                                root.viewModel.selectTailStep(modelData.step)
                                root.revealStep()
                            }
                        }
                    }

                    Item { Layout.fillHeight: true }
                }
            }

            // ── 当前步骤 ──────────────────────────────────────────────────
            PcCard {
                id: stepCard
                Layout.fillWidth: true
                Layout.fillHeight: true
                padding: 22

                cardContent: ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 16

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 12

                            Text {
                                objectName: "calibrationTitle"
                                text: root.stepShown ? root.viewModel.stepNumber + ". " + root.viewModel.itemTitle
                                    : (root.viewModel.tailStep === GuideCalibrationViewModel.SaveStep
                                       ? "保存到 Flash" : "重启读回核对")
                                color: root.theme.titleText
                                font.pixelSize: 20
                                font.weight: Font.DemiBold
                            }
                            Text {
                                Layout.fillWidth: true
                                text: root.stepShown ? root.viewModel.ownerLabel : ""
                                color: root.theme.mutedText
                                font.pixelSize: 14
                                elide: Text.ElideRight
                            }
                            Text {
                                objectName: "calibrationReadyText"
                                visible: root.stepShown
                                text: root.viewModel.readyText
                                color: root.toneInk(root.viewModel.readyTone)
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                            }
                        }

                        BodyText {
                            text: root.stepShown ? root.viewModel.descriptionText
                                : (root.viewModel.tailStep === GuideCalibrationViewModel.SaveStep
                                   ? "把整份 RAM 和两张补偿表写进 Flash。板卡断电后按这份配置启动。"
                                   : "断电重启后重新读回，逐项比对全部参数和两张 256 点表，确认真的存住了。")
                        }
                    }

                    // 操作框：执行中看进度，已完成看去处，其余时候确认现场后开始
                    Rectangle {
                        objectName: "calibrationActionBox"
                        Layout.fillWidth: true
                        implicitHeight: actionColumn.implicitHeight + 28
                        radius: 6
                        color: root.theme.subtleBackground
                        border.width: 1
                        border.color: root.theme.panelLine

                        ColumnLayout {
                            id: actionColumn
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 14
                            anchors.leftMargin: 16
                            anchors.rightMargin: 16
                            spacing: 12

                            BodyText {
                                objectName: "calibrationFeedback"
                                visible: text.length > 0 && !root.viewModel.cancelVisible
                                text: root.viewModel.feedbackText
                            }

                            RowLayout {
                                visible: root.viewModel.cancelVisible
                                Layout.fillWidth: true
                                spacing: 16

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Text {
                                            Layout.fillWidth: true
                                            text: root.viewModel.cancelling ? "正在停机并确认关桥…"
                                                : (root.stepShown ? root.viewModel.doingText : "正在读写 Flash，不要断电")
                                            color: root.theme.headingText
                                            font.pixelSize: 14
                                            font.weight: Font.DemiBold
                                            wrapMode: Text.WordWrap
                                        }
                                        Text {
                                            visible: root.viewModel.progress >= 0
                                            text: Math.round(root.viewModel.progress * 100) + "%"
                                            color: root.theme.headingText
                                            font.family: "Consolas"
                                            font.pixelSize: 14
                                        }
                                    }
                                    PcProgressBar {
                                        visible: root.viewModel.progress >= 0
                                        Layout.fillWidth: true
                                        value: Math.max(0, root.viewModel.progress)
                                    }
                                }
                                PcButton {
                                    objectName: "calibrationCancel"
                                    implicitHeight: 38
                                    text: root.viewModel.cancelling ? "停机中" : "取消动作"
                                    enabled: !root.viewModel.cancelling
                                    onClicked: root.viewModel.requestCancel()
                                }
                            }

                            // 标定步骤
                            ColumnLayout {
                                id: stepBox
                                readonly property bool result: root.finished && !root.redoing
                                readonly property bool blocked: root.viewModel.prereqJumpIndex >= 0
                                visible: root.stepShown && !root.viewModel.cancelVisible
                                Layout.fillWidth: true
                                spacing: 12

                                BodyText {
                                    objectName: "calibrationBanner"
                                    visible: text.length > 0 && !(stepBox.result && root.viewModel.statusBannerTone === "info")
                                    text: root.redoing ? "重跑会覆盖现在的结果。" + root.viewModel.invalidationText
                                                       : root.viewModel.statusBannerText
                                    color: root.redoing ? root.theme.statusWarningInk
                                         : (root.viewModel.statusBannerTone.length > 0 && root.viewModel.statusBannerTone !== "info"
                                            ? root.toneInk(root.viewModel.statusBannerTone) : root.theme.statusWarningInk)
                                }

                                PcCheckBox {
                                    objectName: "calibrationEncoderTable"
                                    visible: root.viewModel.encoderTableVisible && !stepBox.result
                                    enabled: root.viewModel.encoderTableEnabled
                                    text: "同时生成并启用 1×–4× 角度校正表"
                                    checked: root.viewModel.encoderTableChecked
                                    onToggled: {
                                        root.viewModel.encoderTableChecked = checked
                                        checked = Qt.binding(() => root.viewModel.encoderTableChecked)
                                    }
                                }

                                BodyText {
                                    objectName: "calibrationEffect"
                                    visible: root.viewModel.effectVisible && !stepBox.result
                                    text: root.viewModel.effectText
                                    color: root.theme.statusWarningInk
                                }

                                Flow {
                                    visible: root.viewModel.applyLoopInitVisible && !stepBox.result
                                    Layout.fillWidth: true
                                    spacing: 20

                                    PcCheckBox {
                                        objectName: "calibrationApplyLoopInit"
                                        height: 30
                                        enabled: root.viewModel.itemsEnabled
                                        text: "同时写入速度环初值，并启用反电势前馈"
                                        checked: root.viewModel.applyLoopInitChecked
                                        onToggled: {
                                            root.viewModel.applyLoopInitChecked = checked
                                            checked = Qt.binding(() => root.viewModel.applyLoopInitChecked)
                                        }
                                    }
                                    Row {
                                        spacing: 8
                                        Text {
                                            anchors.verticalCenter: parent.verticalCenter
                                            text: "目标带宽"
                                            color: root.theme.controlText
                                            font.pixelSize: 14
                                        }
                                        PcSpinField {
                                            objectName: "calibrationTargetVelBw"
                                            accessibleName: "目标速度环带宽"
                                            implicitWidth: 104
                                            from: 3
                                            to: 80
                                            stepSize: 1
                                            decimals: 1
                                            suffix: "Hz"
                                            enabled: root.viewModel.itemsEnabled && root.viewModel.applyLoopInitChecked
                                            value: root.viewModel.targetVelocityBandwidthHz
                                            onValueEdited: (nextValue) => root.viewModel.targetVelocityBandwidthHz = nextValue
                                        }
                                        Text {
                                            anchors.verticalCenter: parent.verticalCenter
                                            text: "推荐 " + root.viewModel.recommendedVelocityBandwidthHz.toFixed(1).replace(/\.0$/, "") + " Hz"
                                            color: root.theme.mutedText
                                            font.pixelSize: 13
                                        }
                                    }
                                }

                                GridLayout {
                                    Layout.fillWidth: true
                                    columns: stepBox.width < 460 ? 1 : 2
                                    columnSpacing: 12
                                    rowSpacing: 10

                                    PcCheckBox {
                                        objectName: "calibrationSetupConfirm"
                                        visible: !stepBox.result && !stepBox.blocked
                                        Layout.fillWidth: true
                                        wrapLabel: true
                                        text: root.viewModel.setupText
                                        enabled: root.viewModel.itemsEnabled
                                        checked: root.viewModel.setupConfirmed
                                        onToggled: {
                                            root.viewModel.setupConfirmed = checked
                                            checked = Qt.binding(() => root.viewModel.setupConfirmed)
                                        }
                                    }
                                    BodyText {
                                        visible: stepBox.result
                                        text: root.viewModel.statusBannerText.length > 0 && root.viewModel.statusBannerTone !== "info"
                                              ? "" : "结果已读回 RAM。"
                                    }
                                    Item { visible: !stepBox.result && stepBox.blocked; Layout.fillWidth: true }

                                    Row {
                                        Layout.alignment: Qt.AlignRight
                                        spacing: 8

                                        PcButton {
                                            objectName: "calibrationSkipStep"
                                            visible: root.viewModel.canSkipStep && !stepBox.result
                                            implicitHeight: 38
                                            text: "跳过此步"
                                            onClicked: root.viewModel.skipCurrentStep()
                                        }
                                        PcButton {
                                            objectName: "calibrationRedo"
                                            visible: stepBox.result
                                            enabled: root.viewModel.canStartCalibration
                                            implicitHeight: 38
                                            text: "重跑本步"
                                            onClicked: root.redoing = true
                                        }
                                        PcButton {
                                            objectName: "calibrationKeep"
                                            visible: root.redoing
                                            implicitHeight: 38
                                            text: "不重跑"
                                            onClicked: root.redoing = false
                                        }
                                        PcButton {
                                            objectName: "calibrationNextStep"
                                            visible: stepBox.result && root.viewModel.nextStepIndex >= 0 && !root.viewModel.stepLimitsDirty
                                            implicitHeight: 38
                                            variant: "primary"
                                            text: root.viewModel.nextStepLabel
                                            onClicked: root.viewModel.selectItem(root.viewModel.nextStepIndex)
                                        }
                                        PcButton {
                                            objectName: "calibrationGoSave"
                                            visible: stepBox.result && root.viewModel.nextStepIndex < 0 && !root.viewModel.stepLimitsDirty
                                            implicitHeight: 38
                                            variant: "primary"
                                            text: "去保存到 Flash"
                                            onClicked: root.viewModel.selectTailStep(GuideCalibrationViewModel.SaveStep)
                                        }
                                        PcButton {
                                            objectName: "calibrationPrereqJump"
                                            visible: stepBox.blocked && !stepBox.result
                                            implicitHeight: 38
                                            variant: "primary"
                                            text: root.viewModel.prereqJumpLabel
                                            onClicked: root.viewModel.selectItem(root.viewModel.prereqJumpIndex)
                                        }
                                        PcButton {
                                            objectName: "calibrationParamsApply"
                                            visible: root.viewModel.stepLimitsDirty
                                            implicitHeight: 38
                                            variant: "primary"
                                            text: root.viewModel.paramsSyncText === "写入中…" ? "写入中…" : "把限值写入 RAM"
                                            enabled: root.viewModel.paramsApplyEnabled
                                            onClicked: root.viewModel.applyParametersToRam()
                                        }
                                        PcButton {
                                            objectName: "calibrationStart"
                                            visible: !stepBox.result && !stepBox.blocked && !root.viewModel.stepLimitsDirty
                                            implicitHeight: 38
                                            variant: "primary"
                                            text: root.redoing ? "确认重跑" : root.viewModel.startButtonText
                                            enabled: root.viewModel.canStartCalibration && root.viewModel.setupConfirmed
                                            onClicked: {
                                                root.viewModel.requestRunCalibration()
                                                root.redoing = false
                                            }
                                        }
                                    }
                                }

                                Rectangle {
                                    visible: limitFlow.visible
                                    Layout.fillWidth: true
                                    implicitHeight: 1
                                    color: root.theme.panelLine
                                }

                                Flow {
                                    id: limitFlow
                                    objectName: "calibrationLimits"
                                    visible: root.viewModel.stepLimits.length > 0
                                    Layout.fillWidth: true
                                    spacing: 16

                                    Text {
                                        height: 30
                                        text: "本步限值"
                                        color: root.theme.mutedText
                                        font.pixelSize: 14
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    Repeater {
                                        model: root.viewModel.stepLimits
                                        delegate: Row {
                                            id: limitCell
                                            required property var modelData
                                            readonly property string paramKey: String(modelData.key)
                                            spacing: 6

                                            Text {
                                                anchors.verticalCenter: parent.verticalCenter
                                                text: String(limitCell.modelData.label)
                                                color: root.theme.mutedText
                                                font.pixelSize: 14
                                            }
                                            PcSpinField {
                                                id: limitSpin
                                                objectName: "calibrationParam-" + limitCell.paramKey
                                                implicitWidth: 92
                                                showButtons: false
                                                enabled: root.viewModel.paramsEditable
                                                from: Number(limitCell.modelData.minVal)
                                                to: Number(limitCell.modelData.maxVal)
                                                stepSize: Number(limitCell.modelData.step)
                                                decimals: Number(limitCell.modelData.decimals)
                                                suffix: String(limitCell.modelData.unit)
                                                accessibleName: String(limitCell.modelData.label)
                                                value: root.viewModel.paramDraftValue(limitCell.paramKey)
                                                onValueEdited: function(nextValue: double): void {
                                                    root.viewModel.setParamDraftValue(limitCell.paramKey, nextValue)
                                                }
                                                Connections {
                                                    target: root.viewModel
                                                    function onParamValuesChanged(): void {
                                                        limitSpin.value = root.viewModel.paramDraftValue(limitCell.paramKey)
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    PcLink {
                                        objectName: "calibrationParamsReset"
                                        height: 30
                                        text: "恢复默认"
                                        enabled: root.viewModel.paramsEditable
                                        onClicked: root.viewModel.resetParametersToDefault()
                                    }
                                    Text {
                                        objectName: "calibrationParamsSync"
                                        visible: root.viewModel.paramsEditable || root.viewModel.paramsSyncAttention
                                        height: 30
                                        text: root.viewModel.paramsSyncText
                                        color: root.viewModel.paramsSyncAttention ? root.theme.statusWarningInk : root.theme.mutedText
                                        font.pixelSize: 13
                                        verticalAlignment: Text.AlignVCenter
                                        T.ToolTip.visible: syncHover.hovered && root.viewModel.paramsSyncTooltip.length > 0
                                        T.ToolTip.delay: 350
                                        T.ToolTip.text: root.viewModel.paramsSyncTooltip
                                        HoverHandler { id: syncHover }
                                    }
                                }

                                BodyText {
                                    objectName: "calibrationParamsError"
                                    visible: root.viewModel.paramsErrorText.length > 0
                                    text: root.viewModel.paramsErrorText
                                    color: root.theme.statusDangerInk
                                }
                            }

                            // 保存到 Flash
                            RowLayout {
                                visible: root.viewModel.tailStep === GuideCalibrationViewModel.SaveStep && !root.viewModel.cancelVisible
                                Layout.fillWidth: true
                                spacing: 12
                                BodyText {
                                    objectName: "calibrationStorageText"
                                    text: root.viewModel.storageText
                                }
                                PcButton {
                                    objectName: "calibrationSave"
                                    implicitHeight: 38
                                    variant: "primary"
                                    text: "保存到 Flash"
                                    enabled: root.viewModel.canSaveFlash
                                    onClicked: root.viewModel.requestSaveToFlash()
                                }
                            }

                            // 重启读回核对
                            ColumnLayout {
                                visible: root.viewModel.tailStep === GuideCalibrationViewModel.VerifyStep && !root.viewModel.cancelVisible
                                Layout.fillWidth: true
                                spacing: 12

                                BodyText {
                                    text: {
                                        if (!root.viewModel.verifyVisible)
                                            return "这台电脑还没有这块板卡的保存记录，先保存一次才能核对。"
                                        if (root.viewModel.tailItems[0].warn)
                                            return root.viewModel.storageText + "先保存一次，再断电核对。"
                                        return "给板卡断电再上电，重新连上同一块板卡，然后核对。"
                                    }
                                    color: root.viewModel.verifyVisible && root.viewModel.tailItems[0].warn
                                           ? root.theme.statusWarningInk : root.theme.panelText
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 12
                                    PcCheckBox {
                                        objectName: "calibrationRestartConfirm"
                                        visible: root.viewModel.verifyVisible
                                        Layout.fillWidth: true
                                        text: "保存之后，板卡已经断电重启过"
                                        checked: root.viewModel.setupConfirmed
                                        onToggled: {
                                            root.viewModel.setupConfirmed = checked
                                            checked = Qt.binding(() => root.viewModel.setupConfirmed)
                                        }
                                    }
                                    Item { visible: !root.viewModel.verifyVisible; Layout.fillWidth: true }
                                    PcButton {
                                        visible: !root.viewModel.verifyVisible
                                        implicitHeight: 38
                                        variant: "primary"
                                        text: "去保存到 Flash"
                                        onClicked: root.viewModel.selectTailStep(GuideCalibrationViewModel.SaveStep)
                                    }
                                    PcButton {
                                        objectName: "calibrationVerify"
                                        visible: root.viewModel.verifyVisible
                                        implicitHeight: 38
                                        variant: "primary"
                                        text: "开始核对"
                                        enabled: root.viewModel.canVerifyFlash && root.viewModel.setupConfirmed
                                        onClicked: root.viewModel.requestVerifyFlash()
                                    }
                                }
                            }
                        }
                    }

                    RowLayout {
                        visible: root.stepShown
                        Layout.fillWidth: true
                        Layout.bottomMargin: -8
                        Text {
                            Layout.fillWidth: true
                            text: "当前 RAM"
                            color: root.theme.mutedText
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }
                        PcLink {
                            objectName: "calibrationRead"
                            fontSize: 13
                            text: "重新读取"
                            enabled: root.viewModel.canReadRam
                            onClicked: root.viewModel.requestReadRam()
                        }
                    }

                    GridLayout {
                        visible: root.stepShown
                        Layout.fillWidth: true
                        columns: Math.max(1, Math.min(stepCard.width < 520 ? 2 : 4, root.viewModel.metrics.length))
                        columnSpacing: 24
                        rowSpacing: 12
                        uniformCellWidths: true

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
                                    font.pixelSize: 14
                                    elide: Text.ElideRight
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: String(metricCol.modelData.value)
                                    color: root.theme.headingText
                                    font.family: "Consolas"
                                    font.pixelSize: 18
                                    font.weight: Font.DemiBold
                                    fontSizeMode: Text.HorizontalFit
                                    minimumPixelSize: 13
                                    elide: Text.ElideRight
                                }
                            }
                        }
                    }

                    Text {
                        visible: root.stepShown && text.length > 0
                        Layout.fillWidth: true
                        text: root.viewModel.diagNoteText
                        color: root.theme.mutedText
                        font.pixelSize: 13
                        wrapMode: Text.WordWrap
                    }

                    // 256 点补偿表曲线，仅第 4、6、7 步读回并启用后显示
                    ColumnLayout {
                        visible: root.stepShown && root.viewModel.showCurve
                        Layout.fillWidth: true
                        spacing: 3

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: 6

                            Text {
                                text: root.viewModel.curveEncoder ? "角度校正量 / °" : "补偿电流 / mA"
                                color: root.theme.mutedText
                                font.pixelSize: 14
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
                                    font.pixelSize: 12
                                }
                                Item { Layout.fillHeight: true }
                                Text {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignRight
                                    text: "0"
                                    color: root.theme.mutedText
                                    font.family: "Consolas"
                                    font.pixelSize: 12
                                }
                                Item { Layout.fillHeight: true }
                                Text {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignRight
                                    text: root.viewModel.curveScaleMinText
                                    color: root.theme.mutedText
                                    font.family: "Consolas"
                                    font.pixelSize: 12
                                }
                            }

                            GpuTableCurveItem {
                                id: curvePlot
                                objectName: "calibrationCurve"
                                Layout.fillWidth: true
                                Layout.preferredHeight: 140
                                nodes: root.viewModel.curveNodes
                                scale: root.viewModel.curveScale
                                fullScale: root.viewModel.curveFullScale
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

                            Text { text: "0°"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 12 }
                            Item { Layout.fillWidth: true }
                            Text { text: "90°"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 12 }
                            Item { Layout.fillWidth: true }
                            Text { text: "180°"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 12 }
                            Item { Layout.fillWidth: true }
                            Text { text: "270°"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 12 }
                            Item { Layout.fillWidth: true }
                            Text { text: "360°"; color: root.theme.mutedText; font.family: "Consolas"; font.pixelSize: 12 }
                        }
                    }

                    Rectangle {
                        objectName: "calibrationCurveEmpty"
                        visible: root.stepShown && root.viewModel.showCurveEmpty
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
                            text: "还没有启用的 256 点表，跑完这一步后显示曲线。"
                            color: root.theme.mutedText
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                        }
                    }

                    Item { Layout.fillHeight: true }

                    Rectangle {
                        visible: root.stepShown
                        Layout.fillWidth: true
                        implicitHeight: 1
                        color: root.theme.rowLine
                    }

                    GridLayout {
                        visible: root.stepShown
                        Layout.fillWidth: true
                        columns: stepCard.width < 520 ? 1 : 2
                        columnSpacing: 32
                        rowSpacing: 12
                        uniformCellWidths: true

                        SideNote {
                            title: "执行期间"
                            body: root.viewModel.isolationText
                            ink: root.theme.statusSuccessInk
                        }
                        SideNote {
                            title: "重跑的影响"
                            body: root.viewModel.invalidationText
                            ink: root.theme.statusWarningInk
                        }
                    }
                }
            }
        }
    }
}
