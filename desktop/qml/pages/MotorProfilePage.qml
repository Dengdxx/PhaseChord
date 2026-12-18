pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Dialogs
import QtQuick.Layouts
import PhaseChord

Item {
    id: root
    objectName: "motorProfilePage"
    property ThemeManager theme: PcTheme
    required property MotorProfileViewModel viewModel

    readonly property bool narrow: width > 0 && width < 760

    component FieldCellEdit: TextEdit {
        id: ce
        property string sourceText: ""
        property ThemeManager theme: root.theme
        signal cellEdited(string nextText)

        padding: 4
        wrapMode: TextEdit.Wrap
        color: ce.theme.panelText
        selectionColor: ce.theme.selectionBackground
        selectedTextColor: ce.theme.selectionText
        selectByMouse: true
        font.pixelSize: 13
        text: sourceText
        onSourceTextChanged: {
            if (!activeFocus && text !== sourceText)
                text = sourceText
        }
        onTextChanged: {
            if (text !== sourceText)
                cellEdited(text)
        }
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

    FileDialog {
        id: importDialog
        objectName: "motorProfileImportFile"
        title: "导入电机手册档案"
        fileMode: FileDialog.OpenFile
        nameFilters: ["电机手册档案 (*.json)", "所有文件 (*)"]
        onVisibleChanged: root.viewModel.setFileDialogOpen(visible)
        onAccepted: root.viewModel.requestImportUrl(selectedFile)
    }

    FileDialog {
        id: exportDialog
        objectName: "motorProfileExportFile"
        title: "导出电机手册档案"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "json"
        nameFilters: ["电机手册档案 (*.json)", "所有文件 (*)"]
        onVisibleChanged: root.viewModel.setFileDialogOpen(visible)
        onAccepted: root.viewModel.exportToUrl(selectedFile)
    }

    PcDialog {
        id: unsavedDialog
        objectName: "motorProfileUnsaved"
        theme: root.theme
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
                theme: root.theme
                text: "取消"
                onClicked: root.viewModel.cancelPending()
            },
            PcButton {
                theme: root.theme
                text: "不保存"
                onClicked: root.viewModel.confirmPendingDiscard()
            },
            PcButton {
                theme: root.theme
                variant: "primary"
                text: "保存"
                onClicked: root.viewModel.confirmPendingSave()
            }
        ]
    }

    PcDialog {
        id: deleteDialog
        objectName: "motorProfileDeleteConfirmation"
        theme: root.theme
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
                theme: root.theme
                text: "取消"
                onClicked: root.viewModel.cancelPending()
            },
            PcButton {
                theme: root.theme
                variant: "danger"
                text: "删除"
                onClicked: root.viewModel.confirmPendingDelete()
            }
        ]
    }

    PcCard {
        id: shell
        anchors.fill: parent
        anchors.leftMargin: 16
        anchors.rightMargin: 16
        anchors.topMargin: 12
        anchors.bottomMargin: 12
        theme: root.theme
        padding: 0
        contentSpacing: 0

        cardContent: [
            // 顶部标题栏
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: headerCol.implicitHeight + 24
                color: root.theme.headerSurface
                topLeftRadius: 8
                topRightRadius: 8

                ColumnLayout {
                    id: headerCol
                    anchors.fill: parent
                    anchors.leftMargin: 18; anchors.rightMargin: 18
                    anchors.topMargin: 12; anchors.bottomMargin: 12
                    spacing: 4

                    Text {
                        text: "电机档案"
                        color: root.theme.headingText
                        font.pixelSize: 18
                        font.weight: Font.Bold
                    }
                    Text {
                        Layout.fillWidth: true
                        text: "只录手册已有的固有参数，保留名称、原值、单位与条件；切换档案仅用于查看参考。"
                        color: root.theme.mutedText
                        font.pixelSize: 13
                        wrapMode: Text.WordWrap
                    }
                }

                Rectangle {
                    anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                    height: 1; color: root.theme.panelLine
                }
            },

            // 中部工作区：左/上档案列表 + 右/下编辑表单与参数表
            GridLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                columns: root.narrow ? 1 : 2
                columnSpacing: 0
                rowSpacing: 0

                // 档案列表栏
                Rectangle {
                    Layout.fillWidth: root.narrow
                    Layout.preferredWidth: root.narrow ? -1 : 230
                    Layout.fillHeight: !root.narrow
                    Layout.preferredHeight: root.narrow ? 120 : -1
                    color: root.theme.subtleBackground

                    ColumnLayout {
                        anchors.fill: parent
                        spacing: 0

                        RowLayout {
                            visible: !root.narrow
                            Layout.fillWidth: true
                            Layout.leftMargin: 12
                            Layout.rightMargin: 12
                            Layout.topMargin: 10
                            Layout.bottomMargin: 4
                            spacing: 6

                            Text {
                                text: "本机档案"
                                color: root.theme.mutedText
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                            }
                            Item { Layout.fillWidth: true }
                            Text {
                                text: root.viewModel.profiles.length + " 份"
                                color: root.theme.mutedText
                                font.pixelSize: 11
                            }
                        }

                        ListView {
                            id: profileList
                            objectName: "motorProfileList"
                            Accessible.name: "本机电机手册档案"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.leftMargin: 10
                            Layout.rightMargin: 10
                            Layout.topMargin: root.narrow ? 8 : 4
                            Layout.bottomMargin: 10
                            clip: true
                            spacing: 6
                            model: root.viewModel.profiles
                            T.ScrollBar.vertical: T.ScrollBar {}

                            delegate: T.AbstractButton {
                                id: profItem
                                required property var modelData
                                readonly property bool active: String(profItem.modelData.id) === root.viewModel.activeProfileId
                                width: profileList.width
                                leftPadding: 10
                                rightPadding: 10
                                topPadding: 8
                                bottomPadding: 8
                                implicitHeight: profCol.implicitHeight + topPadding + bottomPadding
                                hoverEnabled: true
                                onClicked: root.viewModel.requestSelectProfile(String(profItem.modelData.id))

                                background: Rectangle {
                                    radius: 6
                                    color: profItem.active
                                           ? root.theme.selectionBackground
                                           : (profItem.hovered ? root.theme.controlHover : "transparent")
                                    border.width: profItem.active ? 1 : 0
                                    border.color: root.theme.focusColor
                                }

                                contentItem: ColumnLayout {
                                    id: profCol
                                    spacing: 3
                                    Text {
                                        Layout.fillWidth: true
                                        text: String(profItem.modelData.name)
                                        color: profItem.active ? root.theme.selectionText : root.theme.panelText
                                        font.pixelSize: 13
                                        font.weight: profItem.active ? Font.DemiBold : Font.Normal
                                        wrapMode: Text.WordWrap
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        visible: String(profItem.modelData.subtitle).length > 0
                                        text: String(profItem.modelData.subtitle)
                                        color: profItem.active ? root.theme.selectionText : root.theme.mutedText
                                        font.pixelSize: 11
                                        wrapMode: Text.WordWrap
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        text: String(profItem.modelData.fieldCountText)
                                        color: profItem.active ? root.theme.selectionText : root.theme.mutedText
                                        font.pixelSize: 11
                                    }
                                }
                            }
                        }
                    }

                    Rectangle {
                        visible: !root.narrow
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        width: 1
                        color: root.theme.panelLine
                    }
                    Rectangle {
                        visible: root.narrow
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 1
                        color: root.theme.panelLine
                    }
                }

                // 右侧编辑滚动区
                Flickable {
                    id: editorScroll
                    objectName: "motorProfileEditorScroll"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    contentWidth: width
                    contentHeight: editorCol.implicitHeight + 28
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    T.ScrollBar.vertical: T.ScrollBar {}

                    ColumnLayout {
                        id: editorCol
                        x: 18; y: 14
                        width: Math.max(240, editorScroll.width - 36)
                        spacing: 10

                        // 工具栏
                        Flow {
                            Layout.fillWidth: true
                            spacing: 8

                            PcButton {
                                objectName: "motorProfileNew"
                                theme: root.theme
                                text: "新建档案"
                                onClicked: root.viewModel.requestNewProfile()
                            }
                            PcButton {
                                objectName: "motorProfileImport"
                                theme: root.theme
                                text: "导入 JSON"
                                onClicked: importDialog.open()
                            }
                            PcButton {
                                objectName: "motorProfileExport"
                                theme: root.theme
                                text: "导出 JSON"
                                enabled: root.viewModel.canExport
                                onClicked: root.viewModel.requestExport()
                            }
                            PcTextField {
                                id: filterField
                                objectName: "motorProfileFilter"
                                theme: root.theme
                                implicitWidth: 196
                                clearable: true
                                placeholderText: "筛选参数名 / 值 / 备注…"
                                accessibleName: "筛选参数"
                                text: root.viewModel.filterText
                                onTextEdited: function(t: string): void { root.viewModel.filterText = t }
                                Connections {
                                    target: root.viewModel
                                    function onStateChanged(): void {
                                        if (filterField.text !== root.viewModel.filterText)
                                            filterField.text = root.viewModel.filterText
                                    }
                                }
                            }
                            Text {
                                objectName: "motorProfileFieldCount"
                                text: root.viewModel.fieldCountText
                                color: root.theme.mutedText
                                font.pixelSize: 13
                            }
                            PcButton {
                                objectName: "motorProfileDelete"
                                theme: root.theme
                                variant: "danger"
                                text: "删除档案"
                                enabled: root.viewModel.canDelete
                                onClicked: root.viewModel.requestDeleteProfile()
                            }
                        }

                        // 元信息 6 字段
                        GridLayout {
                            Layout.fillWidth: true
                            columns: root.narrow ? 2 : 3
                            columnSpacing: 12
                            rowSpacing: 8

                            ColumnLayout {
                                Layout.fillWidth: true; spacing: 4
                                Text { text: "档案名"; color: root.theme.mutedText; font.pixelSize: 12 }
                                PcTextField {
                                    id: fName; objectName: "motorProfileName"; theme: root.theme; Layout.fillWidth: true
                                    accessibleName: "档案名"; text: root.viewModel.name
                                    onTextEdited: function(t: string): void { root.viewModel.name = t }
                                    Connections { target: root.viewModel; function onStateChanged(): void { if (fName.text !== root.viewModel.name) fName.text = root.viewModel.name } }
                                }
                            }
                            ColumnLayout {
                                Layout.fillWidth: true; spacing: 4
                                Text { text: "厂家（可空）"; color: root.theme.mutedText; font.pixelSize: 12 }
                                PcTextField {
                                    id: fMfg; objectName: "motorProfileManufacturer"; theme: root.theme; Layout.fillWidth: true
                                    accessibleName: "厂家（可空）"; text: root.viewModel.manufacturer
                                    onTextEdited: function(t: string): void { root.viewModel.manufacturer = t }
                                    Connections { target: root.viewModel; function onStateChanged(): void { if (fMfg.text !== root.viewModel.manufacturer) fMfg.text = root.viewModel.manufacturer } }
                                }
                            }
                            ColumnLayout {
                                Layout.fillWidth: true; spacing: 4
                                Text { text: "型号（可空）"; color: root.theme.mutedText; font.pixelSize: 12 }
                                PcTextField {
                                    id: fModel; objectName: "motorProfileModel"; theme: root.theme; Layout.fillWidth: true
                                    accessibleName: "型号（可空）"; text: root.viewModel.model
                                    onTextEdited: function(t: string): void { root.viewModel.model = t }
                                    Connections { target: root.viewModel; function onStateChanged(): void { if (fModel.text !== root.viewModel.model) fModel.text = root.viewModel.model } }
                                }
                            }
                            ColumnLayout {
                                Layout.fillWidth: true; spacing: 4
                                Text { text: "手册版本（可空）"; color: root.theme.mutedText; font.pixelSize: 12 }
                                PcTextField {
                                    id: fRev; objectName: "motorProfileRevision"; theme: root.theme; Layout.fillWidth: true
                                    accessibleName: "手册版本（可空）"; text: root.viewModel.revision
                                    onTextEdited: function(t: string): void { root.viewModel.revision = t }
                                    Connections { target: root.viewModel; function onStateChanged(): void { if (fRev.text !== root.viewModel.revision) fRev.text = root.viewModel.revision } }
                                }
                            }
                            ColumnLayout {
                                Layout.fillWidth: true; spacing: 4
                                Text { text: "手册名称 / 来源（可空）"; color: root.theme.mutedText; font.pixelSize: 12 }
                                PcTextField {
                                    id: fSrcTitle; objectName: "motorProfileSourceTitle"; theme: root.theme; Layout.fillWidth: true
                                    accessibleName: "手册名称 / 来源（可空）"; text: root.viewModel.sourceTitle
                                    onTextEdited: function(t: string): void { root.viewModel.sourceTitle = t }
                                    Connections { target: root.viewModel; function onStateChanged(): void { if (fSrcTitle.text !== root.viewModel.sourceTitle) fSrcTitle.text = root.viewModel.sourceTitle } }
                                }
                            }
                            ColumnLayout {
                                Layout.fillWidth: true; spacing: 4
                                Text { text: "本机手册路径（可空）"; color: root.theme.mutedText; font.pixelSize: 12 }
                                PcTextField {
                                    id: fSrcPath; objectName: "motorProfileSourcePath"; theme: root.theme; Layout.fillWidth: true
                                    accessibleName: "本机手册路径（可空）"; text: root.viewModel.sourcePath
                                    onTextEdited: function(t: string): void { root.viewModel.sourcePath = t }
                                    Connections { target: root.viewModel; function onStateChanged(): void { if (fSrcPath.text !== root.viewModel.sourcePath) fSrcPath.text = root.viewModel.sourcePath } }
                                }
                            }
                        }

                        // 多行档案备注
                        Text { text: "档案备注"; color: root.theme.mutedText; font.pixelSize: 12 }
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: 54
                            radius: 5
                            color: root.theme.surface
                            border.width: notesArea.activeFocus ? 2 : 1
                            border.color: notesArea.activeFocus ? root.theme.focusColor : root.theme.controlLine

                            T.ScrollView {
                                anchors.fill: parent
                                anchors.margins: 4
                                T.TextArea {
                                    id: notesArea
                                    objectName: "motorProfileNotes"
                                    text: root.viewModel.notes
                                    color: root.theme.controlText
                                    selectionColor: root.theme.selectionBackground
                                    selectedTextColor: root.theme.selectionText
                                    font.pixelSize: 13
                                    wrapMode: TextEdit.Wrap
                                    background: null
                                    onTextChanged: {
                                        if (text !== root.viewModel.notes)
                                            root.viewModel.notes = text
                                    }
                                    Connections {
                                        target: root.viewModel
                                        function onStateChanged(): void {
                                            if (notesArea.text !== root.viewModel.notes)
                                                notesArea.text = root.viewModel.notes
                                        }
                                    }
                                }
                            }
                        }

                        // 原始参数表格
                        Rectangle {
                            id: fieldsBox
                            Layout.fillWidth: true
                            implicitHeight: Math.max(210, Math.min(420, 32 + fieldsList.contentHeight))
                            radius: 6
                            color: root.theme.surface
                            border.width: 1
                            border.color: root.theme.panelLine
                            clip: true

                            readonly property real dataWidth: Math.max(360, width - 38)

                            ColumnLayout {
                                anchors.fill: parent
                                spacing: 0

                                // 表头
                                Rectangle {
                                    Layout.fillWidth: true
                                    implicitHeight: 30
                                    color: root.theme.headerSurface

                                    Row {
                                        anchors.fill: parent
                                        anchors.leftMargin: 6
                                        anchors.rightMargin: 6
                                        Text { width: fieldsBox.dataWidth * 0.18; height: 30; text: "参数原名"; color: root.theme.panelMuted; font.pixelSize: 12; font.weight: Font.DemiBold; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight }
                                        Text { width: fieldsBox.dataWidth * 0.21; height: 30; text: "原始值/范围/文本"; color: root.theme.panelMuted; font.pixelSize: 12; font.weight: Font.DemiBold; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight }
                                        Text { width: fieldsBox.dataWidth * 0.11; height: 30; text: "原始单位"; color: root.theme.panelMuted; font.pixelSize: 12; font.weight: Font.DemiBold; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight }
                                        Text { width: fieldsBox.dataWidth * 0.41; height: 30; text: "条件/原文备注"; color: root.theme.panelMuted; font.pixelSize: 12; font.weight: Font.DemiBold; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight }
                                        Text { width: fieldsBox.dataWidth * 0.09; height: 30; text: "页码"; color: root.theme.panelMuted; font.pixelSize: 12; font.weight: Font.DemiBold; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight }
                                        Item { width: 32; height: 30 }
                                    }

                                    Rectangle {
                                        anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                                        height: 1; color: root.theme.panelLine
                                    }
                                }

                                ListView {
                                    id: fieldsList
                                    objectName: "motorProfileFields"
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    clip: true
                                    boundsBehavior: Flickable.StopAtBounds
                                    model: root.viewModel.fieldsModel
                                    T.ScrollBar.vertical: T.ScrollBar {}

                                    delegate: Rectangle {
                                        id: fRow
                                        required property int index
                                        required property string name
                                        required property string value
                                        required property string unit
                                        required property string notes
                                        required property string page
                                        required property bool matchesFilter

                                        visible: matchesFilter
                                        width: fieldsList.width
                                        height: matchesFilter ? Math.max(36, rowGrid.implicitHeight + 10) : 0
                                        color: (index % 2 === 1) ? root.theme.alternateSurface : root.theme.surface

                                        Row {
                                            id: rowGrid
                                            x: 6; y: 5
                                            width: parent.width - 12

                                            FieldCellEdit { theme: root.theme; width: fieldsBox.dataWidth * 0.18; sourceText: fRow.name; onCellEdited: function(t: string): void { root.viewModel.fieldsModel.setCell(fRow.index, 0, t) } }
                                            FieldCellEdit { theme: root.theme; width: fieldsBox.dataWidth * 0.21; sourceText: fRow.value; onCellEdited: function(t: string): void { root.viewModel.fieldsModel.setCell(fRow.index, 1, t) } }
                                            FieldCellEdit { theme: root.theme; width: fieldsBox.dataWidth * 0.11; sourceText: fRow.unit; onCellEdited: function(t: string): void { root.viewModel.fieldsModel.setCell(fRow.index, 2, t) } }
                                            FieldCellEdit { theme: root.theme; width: fieldsBox.dataWidth * 0.41; sourceText: fRow.notes; onCellEdited: function(t: string): void { root.viewModel.fieldsModel.setCell(fRow.index, 3, t) } }
                                            FieldCellEdit { theme: root.theme; width: fieldsBox.dataWidth * 0.09; sourceText: fRow.page; onCellEdited: function(t: string): void { root.viewModel.fieldsModel.setCell(fRow.index, 4, t) } }

                                            PcButton {
                                                objectName: "motorProfileRemoveRow"
                                                theme: root.theme
                                                variant: "ghost"
                                                Accessible.name: "删除此参数行"
                                                implicitWidth: 28
                                                implicitHeight: 28
                                                text: "×"
                                                onClicked: root.viewModel.removeRow(fRow.index)
                                            }
                                        }

                                        Rectangle {
                                            visible: fRow.matchesFilter
                                            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                                            height: 1; color: root.theme.rowLine
                                        }
                                    }
                                }
                            }
                        }

                        Text {
                            visible: root.viewModel.totalFieldCount === 0
                            Layout.fillWidth: true
                            text: "手册给出什么就添加什么，没有的参数不占空行。"
                            color: root.theme.mutedText
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                        }

                        PcButton {
                            objectName: "motorProfileAddRow"
                            theme: root.theme
                            text: "+ 添加手册参数"
                            onClicked: root.viewModel.addRow()
                        }
                    }
                }
            },

            // 底部保存栏
            Rectangle {
                objectName: "motorProfileFooter"
                Layout.fillWidth: true
                implicitHeight: footerRow.implicitHeight + 20
                color: root.theme.surface
                bottomLeftRadius: 8
                bottomRightRadius: 8

                Rectangle {
                    anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                    height: 1; color: root.theme.panelLine
                }

                RowLayout {
                    id: footerRow
                    anchors.fill: parent
                    anchors.leftMargin: 18; anchors.rightMargin: 18
                    anchors.topMargin: 10; anchors.bottomMargin: 10
                    spacing: 10

                    Text {
                        id: statusLbl
                        objectName: "motorProfileStatus"
                        Layout.fillWidth: true
                        text: root.viewModel.statusText
                        color: root.viewModel.statusError ? root.theme.statusDangerInk : root.theme.mutedText
                        font.pixelSize: 13
                        elide: Text.ElideRight
                        T.ToolTip.visible: statusHover.hovered && statusLbl.truncated
                        T.ToolTip.text: statusLbl.text
                        HoverHandler { id: statusHover }
                    }

                    PcButton {
                        objectName: "motorProfileSave"
                        theme: root.theme
                        variant: "primary"
                        text: "保存档案"
                        onClicked: root.viewModel.saveDraft()
                    }
                }
            }
        ]
    }
}
