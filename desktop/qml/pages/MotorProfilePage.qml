pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

Item {
    id: root
    objectName: "motorProfilePage"
    property ThemeManager theme: PcTheme
    required property MotorProfileViewModel viewModel

    readonly property bool narrow: width > 0 && width < 760

    function newProfile(): void {
        viewModel.requestNewProfile()
        if (viewModel.editing) nameField.focusInput()
    }

    Connections {
        target: root.viewModel
        function onExportFileDialogRequested(): void {
            exportDialog.open()
        }
        function onStateChanged(): void {
            if (root.viewModel.pendingConfirmKind === "unsaved") {
                unsavedDialog.open()
            } else {
                if (unsavedDialog.opened) unsavedDialog.close()
            }
            if (root.viewModel.pendingConfirmKind === "delete") {
                deleteDialog.open()
            } else {
                if (deleteDialog.opened) deleteDialog.close()
            }
        }
    }

    NativeFileDialog {
        id: importDialog
        objectName: "motorProfileImportFile"
        title: "导入电机手册档案"
        mode: NativeFileDialog.OpenFile
        nameFilters: ["电机手册档案 (*.json)", "所有文件 (*)"]
        onVisibleChanged: root.viewModel.setFileDialogOpen(visible)
        onAccepted: root.viewModel.requestImportUrl(selectedFile)
    }

    NativeFileDialog {
        id: exportDialog
        objectName: "motorProfileExportFile"
        title: "导出电机手册档案"
        mode: NativeFileDialog.SaveFile
        defaultSuffix: "json"
        nameFilters: ["电机手册档案 (*.json)", "所有文件 (*)"]
        onVisibleChanged: root.viewModel.setFileDialogOpen(visible)
        onAccepted: root.viewModel.exportToUrl(selectedFile)
    }

    PcDialog {
        id: unsavedDialog
        objectName: "motorProfileUnsaved"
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
                text: "取消"
                onClicked: root.viewModel.cancelPending()
            },
            PcButton {
                text: "不保存"
                onClicked: root.viewModel.confirmPendingDiscard()
            },
            PcButton {
                variant: "primary"
                text: "保存"
                onClicked: root.viewModel.confirmPendingSave()
            }
        ]
    }

    PcDialog {
        id: deleteDialog
        objectName: "motorProfileDeleteConfirmation"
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
                text: "取消"
                onClicked: root.viewModel.cancelPending()
            },
            PcButton {
                variant: "danger"
                text: "删除"
                onClicked: root.viewModel.confirmPendingDelete()
            }
        ]
    }

    component Label: Text {
        color: root.theme.mutedText
        font.pixelSize: 13
        elide: Text.ElideRight
    }

    component MetaField: ColumnLayout {
        id: meta
        property string label: ""
        property string value: ""
        property alias fieldName: metaInput.objectName
        signal edited(string text)
        function focusInput(): void { metaInput.forceActiveFocus() }

        Layout.fillWidth: true
        Layout.preferredWidth: 1
        spacing: 4
        Label { text: meta.label }
        PcTextField {
            id: metaInput
            Layout.fillWidth: true
            implicitHeight: 32
            accessibleName: meta.label
            onTextEdited: function(text: string): void { meta.edited(text) }
            Binding on text { value: meta.value }
        }
    }

    // 参数格：只读时就是文字，可以选中复制；编辑时出现输入框。
    component FieldCell: Rectangle {
        id: cell
        property string sourceText: ""
        property bool strong: false
        property alias input: edit
        signal cellEdited(string text)

        implicitHeight: edit.implicitHeight
        radius: 5
        color: root.viewModel.editing ? root.theme.surface : "transparent"
        border.width: !root.viewModel.editing ? 0 : (edit.activeFocus ? 2 : 1)
        border.color: edit.activeFocus ? root.theme.focusColor : root.theme.controlLine

        TextEdit {
            id: edit
            anchors.fill: parent
            padding: 7
            leftPadding: root.viewModel.editing ? 8 : 0
            readOnly: !root.viewModel.editing
            activeFocusOnTab: root.viewModel.editing
            KeyNavigation.priority: KeyNavigation.BeforeItem
            wrapMode: TextEdit.Wrap
            color: cell.strong ? root.theme.headingText : root.theme.panelText
            selectionColor: root.theme.selectionBackground
            selectedTextColor: root.theme.selectionText
            selectByMouse: true
            font.pixelSize: 14
            font.weight: cell.strong && !root.viewModel.editing ? Font.DemiBold : Font.Normal
            text: cell.sourceText
            onTextChanged: if (text !== cell.sourceText) cell.cellEdited(text)
            Connections {
                target: cell
                function onSourceTextChanged(): void {
                    if (edit.text !== cell.sourceText) edit.text = cell.sourceText
                }
            }
        }
    }

    component FieldRow: Item {
        id: fieldRow
        required property int index
        required property string name
        required property string value
        required property string unit
        required property string notes
        required property string page
        required property bool matchesFilter

        function focusName(): void { nameCell.input.forceActiveFocus() }
        function setCell(column: int, text: string): void {
            root.viewModel.fieldsModel.setCell(index, column, text)
        }

        visible: matchesFilter
        width: ListView.view ? ListView.view.width : 0
        height: matchesFilter ? cells.height + (root.viewModel.editing ? 8 : 1) : 0

        Row {
            id: cells
            y: root.viewModel.editing ? 4 : 0
            spacing: table.gap

            FieldCell {
                id: nameCell
                width: table.usable * table.shares[0]
                sourceText: fieldRow.name
                onCellEdited: function(text: string): void { fieldRow.setCell(0, text) }
            }
            FieldCell {
                width: table.usable * table.shares[1]
                strong: true
                sourceText: fieldRow.value
                onCellEdited: function(text: string): void { fieldRow.setCell(1, text) }
            }
            FieldCell {
                width: table.usable * table.shares[2]
                sourceText: fieldRow.unit
                onCellEdited: function(text: string): void { fieldRow.setCell(2, text) }
            }
            FieldCell {
                width: table.usable * table.shares[3]
                sourceText: fieldRow.notes
                onCellEdited: function(text: string): void { fieldRow.setCell(3, text) }
            }
            FieldCell {
                width: table.usable * table.shares[4]
                sourceText: fieldRow.page
                onCellEdited: function(text: string): void { fieldRow.setCell(4, text) }
            }
            PcButton {
                objectName: "motorProfileRemoveRow"
                visible: root.viewModel.editing
                variant: "ghost"
                Accessible.name: "删除" + fieldRow.name
                implicitWidth: 28
                implicitHeight: 30
                leftPadding: 4
                text: "×"
                onClicked: root.viewModel.removeRow(fieldRow.index)
            }
        }
        Rectangle {
            anchors.bottom: parent.bottom
            width: parent.width
            height: 1
            color: root.theme.rowLine
        }
    }

    GridLayout {
        anchors.fill: parent
        anchors.margins: 12
        columns: root.narrow ? 1 : 2
        columnSpacing: 12
        rowSpacing: 12

        // ── 本机档案 ──────────────────────────────────────────────────────
        PcCard {
            padding: 10
            contentSpacing: 8
            Layout.fillWidth: root.narrow
            Layout.preferredWidth: root.narrow ? -1 : 220
            Layout.fillHeight: !root.narrow

            cardContent: [
                RowLayout {
                    Layout.fillWidth: true
                    Layout.margins: 6
                    Layout.bottomMargin: 0
                    Text {
                        Layout.fillWidth: true
                        text: "本机档案"
                        color: root.theme.headingText
                        font.pixelSize: 15
                        font.weight: Font.Bold
                    }
                    Label { text: root.viewModel.profiles.length + " 份" }
                },

                ListView {
                    id: profileList
                    objectName: "motorProfileList"
                    Accessible.name: "本机档案"
                    Layout.fillWidth: true
                    Layout.fillHeight: !root.narrow
                    Layout.preferredHeight: root.narrow ? Math.min(118, contentHeight) : -1
                    clip: true
                    spacing: 2
                    boundsBehavior: Flickable.StopAtBounds
                    model: root.viewModel.profiles
                    T.ScrollBar.vertical: T.ScrollBar {}

                    delegate: T.AbstractButton {
                        id: profileItem
                        required property var modelData
                        readonly property bool active: String(modelData.id) === root.viewModel.activeProfileId
                        width: profileList.width
                        padding: 10
                        topPadding: 8
                        bottomPadding: 8
                        implicitHeight: profileText.implicitHeight + 16
                        focusPolicy: Qt.StrongFocus
                        hoverEnabled: true
                        onClicked: root.viewModel.requestSelectProfile(String(modelData.id))

                        background: Rectangle {
                            radius: 6
                            color: profileItem.active ? root.theme.selectionBackground
                                 : (profileItem.hovered ? root.theme.controlHover : "transparent")
                            border.width: profileItem.visualFocus ? 2 : 0
                            border.color: root.theme.focusColor
                        }
                        contentItem: Column {
                            id: profileText
                            spacing: 1
                            Text {
                                width: parent.width
                                text: String(profileItem.modelData.name)
                                color: profileItem.active ? root.theme.selectionText : root.theme.panelText
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                                wrapMode: Text.WordWrap
                            }
                            Label {
                                width: parent.width
                                text: String(profileItem.modelData.subtitle)
                                wrapMode: Text.WordWrap
                                color: profileItem.active ? root.theme.selectionText : root.theme.mutedText
                            }
                        }
                    }
                },

                GridLayout {
                    Layout.fillWidth: true
                    columns: root.narrow ? 2 : 1
                    uniformCellWidths: true
                    columnSpacing: 8
                    rowSpacing: 8
                    PcButton {
                        objectName: "motorProfileNew"
                        Layout.fillWidth: true
                        text: "新建档案"
                        onClicked: root.newProfile()
                    }
                    PcButton {
                        objectName: "motorProfileImport"
                        Layout.fillWidth: true
                        text: "导入 JSON…"
                        onClicked: importDialog.open()
                    }
                }
            ]
        }

        // ── 档案内容 ──────────────────────────────────────────────────────
        PcCard {
            id: detail
            readonly property bool empty: root.viewModel.activeProfileId.length === 0 && !root.viewModel.editing
            padding: 0
            Layout.fillWidth: true
            Layout.fillHeight: true

            cardContent: [
                ColumnLayout {
                    visible: detail.empty
                    Layout.alignment: Qt.AlignCenter
                    spacing: 10
                    Text {
                        Layout.alignment: Qt.AlignHCenter
                        text: "还没有电机档案"
                        color: root.theme.headingText
                        font.pixelSize: 18
                        font.weight: Font.Bold
                    }
                    Text {
                        Layout.alignment: Qt.AlignHCenter
                        text: "把手册里的参数存下来，调试时对照着看。"
                        color: root.theme.panelText
                        font.pixelSize: 14
                    }
                    PcButton {
                        Layout.alignment: Qt.AlignHCenter
                        variant: "primary"
                        text: "新建档案"
                        onClicked: root.newProfile()
                    }
                },

                // 标题和操作不随内容滚动，保存按钮一直在。
                RowLayout {
                    id: head
                    visible: !detail.empty
                    Layout.fillWidth: true
                    Layout.margins: 18
                    Layout.bottomMargin: 0
                    spacing: 8

                    Text {
                        Layout.maximumWidth: detail.width * 0.5
                        text: !root.viewModel.editing ? root.viewModel.name
                            : (root.viewModel.activeProfileId.length > 0 ? "编辑档案" : "新建档案")
                        color: root.theme.titleText
                        font.pixelSize: 20
                        font.weight: Font.Bold
                        elide: Text.ElideRight
                    }
                    Label {
                        objectName: "motorProfileStatus"
                        Layout.fillWidth: true
                        Layout.leftMargin: 8
                        text: root.viewModel.statusText
                        color: root.viewModel.statusError ? root.theme.statusDangerInk : root.theme.mutedText
                        font.pixelSize: 14
                        T.ToolTip.visible: statusHover.hovered && truncated
                        T.ToolTip.text: text
                        HoverHandler { id: statusHover }
                    }
                    PcButton {
                        objectName: "motorProfileEdit"
                        visible: !root.viewModel.editing
                        text: "编辑"
                        onClicked: root.viewModel.startEditing()
                    }
                    PcButton {
                        objectName: "motorProfileExport"
                        visible: !root.viewModel.editing
                        text: "导出 JSON…"
                        enabled: root.viewModel.canExport
                        onClicked: root.viewModel.requestExport()
                    }
                    PcButton {
                        objectName: "motorProfileDelete"
                        visible: !root.viewModel.editing
                        variant: "danger"
                        text: "删除"
                        enabled: root.viewModel.canDelete
                        onClicked: root.viewModel.requestDeleteProfile()
                    }
                    PcButton {
                        objectName: "motorProfileCancel"
                        visible: root.viewModel.editing
                        text: "取消"
                        onClicked: root.viewModel.cancelEditing()
                    }
                    PcButton {
                        objectName: "motorProfileSave"
                        visible: root.viewModel.editing
                        variant: "primary"
                        text: "保存档案"
                        onClicked: root.viewModel.saveDraft()
                    }
                },

                Flickable {
                    id: detailScroll
                    visible: !detail.empty
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    contentWidth: width
                    contentHeight: Math.max(height, detailColumn.implicitHeight + 30)
                    interactive: contentHeight > height
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    T.ScrollBar.vertical: T.ScrollBar {}

                    ColumnLayout {
                        id: detailColumn
                        x: 18
                        y: 12
                        width: detailScroll.width - 36
                        height: detailScroll.contentHeight - 30
                        spacing: 14

                        Text {
                            visible: !root.viewModel.editing && text.length > 0
                            Layout.fillWidth: true
                            Layout.topMargin: -8
                            text: [[root.viewModel.manufacturer, root.viewModel.model, root.viewModel.revision,
                                    root.viewModel.sourceTitle].filter(part => part.length > 0).join(" · "),
                                   root.viewModel.sourcePath, root.viewModel.notes].filter(line => line.length > 0).join("\n")
                            color: root.theme.panelText
                            font.pixelSize: 14
                            lineHeight: 1.3
                            wrapMode: Text.WordWrap
                        }

                        Rectangle {
                            visible: !root.viewModel.editing && root.viewModel.keyFields.length > 0
                            Layout.fillWidth: true
                            implicitHeight: keyGrid.implicitHeight + 24
                            radius: 6
                            color: root.theme.subtleBackground
                            GridLayout {
                                id: keyGrid
                                anchors.fill: parent
                                anchors.margins: 12
                                anchors.leftMargin: 18
                                anchors.rightMargin: 18
                                columns: Math.max(2, Math.min(6, Math.floor(width / 128)))
                                columnSpacing: 20
                                rowSpacing: 10
                                uniformCellWidths: true
                                Repeater {
                                    model: root.viewModel.keyFields
                                    delegate: ColumnLayout {
                                        id: keyField
                                        required property var modelData
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        spacing: 2
                                        Label { Layout.fillWidth: true; text: String(keyField.modelData.name) }
                                        Text {
                                            Layout.fillWidth: true
                                            text: String(keyField.modelData.text)
                                            color: root.theme.headingText
                                            font.family: "Consolas"
                                            font.pixelSize: 18
                                            font.weight: Font.DemiBold
                                            elide: Text.ElideRight
                                        }
                                    }
                                }
                            }
                        }

                        GridLayout {
                            visible: root.viewModel.editing
                            Layout.fillWidth: true
                            columns: Math.max(2, Math.min(3, Math.floor(width / 220)))
                            columnSpacing: 14
                            rowSpacing: 10

                            MetaField {
                                id: nameField
                                fieldName: "motorProfileName"
                                label: "档案名"
                                value: root.viewModel.name
                                onEdited: function(text: string): void { root.viewModel.name = text }
                            }
                            MetaField {
                                fieldName: "motorProfileManufacturer"
                                label: "厂家"
                                value: root.viewModel.manufacturer
                                onEdited: function(text: string): void { root.viewModel.manufacturer = text }
                            }
                            MetaField {
                                fieldName: "motorProfileModel"
                                label: "型号"
                                value: root.viewModel.model
                                onEdited: function(text: string): void { root.viewModel.model = text }
                            }
                            MetaField {
                                fieldName: "motorProfileRevision"
                                label: "手册版本"
                                value: root.viewModel.revision
                                onEdited: function(text: string): void { root.viewModel.revision = text }
                            }
                            MetaField {
                                fieldName: "motorProfileSourceTitle"
                                label: "手册名称或来源"
                                value: root.viewModel.sourceTitle
                                onEdited: function(text: string): void { root.viewModel.sourceTitle = text }
                            }
                            MetaField {
                                fieldName: "motorProfileSourcePath"
                                label: "手册在本机的位置"
                                value: root.viewModel.sourcePath
                                onEdited: function(text: string): void { root.viewModel.sourcePath = text }
                            }

                            ColumnLayout {
                                Layout.columnSpan: parent.columns
                                Layout.fillWidth: true
                                spacing: 4
                                Label { text: "备注" }
                                Rectangle {
                                    Layout.fillWidth: true
                                    implicitHeight: 54
                                    radius: 5
                                    color: root.theme.surface
                                    border.width: notesArea.activeFocus ? 2 : 1
                                    border.color: notesArea.activeFocus ? root.theme.focusColor : root.theme.controlLine

                                    T.ScrollView {
                                        anchors.fill: parent
                                        anchors.margins: 2
                                        T.TextArea {
                                            id: notesArea
                                            objectName: "motorProfileNotes"
                                            Accessible.name: "备注"
                                            color: root.theme.controlText
                                            selectionColor: root.theme.selectionBackground
                                            selectedTextColor: root.theme.selectionText
                                            font.pixelSize: 14
                                            wrapMode: TextEdit.Wrap
                                            background: null
                                            onTextChanged: {
                                                if (text !== root.viewModel.notes) root.viewModel.notes = text
                                            }
                                            Binding on text { value: root.viewModel.notes }
                                        }
                                    }
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 14
                            PcTextField {
                                objectName: "motorProfileFilter"
                                implicitWidth: 240
                                implicitHeight: 32
                                clearable: true
                                placeholderText: "筛选参数名、值或备注"
                                accessibleName: "筛选参数"
                                onTextEdited: function(text: string): void { root.viewModel.filterText = text }
                                Binding on text { value: root.viewModel.filterText }
                            }
                            Label {
                                objectName: "motorProfileFieldCount"
                                text: root.viewModel.fieldCountText
                            }
                            Label {
                                Layout.fillWidth: true
                                text: "按手册原文保存，不会写进板卡，也不参与控制。"
                            }
                            PcButton {
                                objectName: "motorProfileAddRow"
                                visible: root.viewModel.editing
                                text: "添加参数"
                                onClicked: {
                                    const row = root.viewModel.addRow()
                                    fieldsList.positionViewAtIndex(row, ListView.End)
                                    const added = fieldsList.itemAtIndex(row) as FieldRow
                                    added.focusName()
                                }
                            }
                        }

                        ColumnLayout {
                            id: table
                            // 参数原名、原始值、单位、条件与备注、页码
                            readonly property list<real> shares: [0.19, 0.21, 0.13, 0.39, 0.08]
                            readonly property real usable: width - (root.viewModel.editing ? 40 : 10) - 4 * gap
                            readonly property int gap: root.viewModel.editing ? 4 : 14
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumHeight: 200
                            spacing: 0

                            Row {
                                spacing: table.gap
                                Repeater {
                                    model: ["参数原名", "原始值", "单位", "条件与备注", "页码"]
                                    delegate: Label {
                                        required property int index
                                        required property string modelData
                                        width: table.usable * table.shares[index]
                                        height: 30
                                        verticalAlignment: Text.AlignVCenter
                                        text: modelData
                                    }
                                }
                            }
                            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: root.theme.controlLine }

                            ListView {
                                id: fieldsList
                                objectName: "motorProfileFields"
                                Accessible.name: "手册参数表"
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                clip: true
                                boundsBehavior: Flickable.StopAtBounds
                                model: root.viewModel.fieldsModel
                                T.ScrollBar.vertical: T.ScrollBar {}

                                Text {
                                    visible: text.length > 0
                                    y: 24
                                    width: fieldsList.width
                                    text: fieldsList.contentHeight > 0 ? ""
                                        : root.viewModel.totalFieldCount > 0 ? "没有符合筛选条件的参数。"
                                        : root.viewModel.editing ? "手册给出什么就添加什么，没有的不用占空行。"
                                        : "这份档案还没有参数，点“编辑”添加。"
                                    color: root.theme.mutedText
                                    font.pixelSize: 14
                                }

                                delegate: FieldRow {}
                            }
                        }
                    }
                }
            ]
        }
    }
}
