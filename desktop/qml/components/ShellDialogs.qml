pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

// 全工作台共用的两个确认：保存到 Flash，以及带着输出或未保存改动关闭窗口。
Item {
    id: root
    required property WorkbenchApp app

    component Body: Text {
        Layout.fillWidth: true
        color: PcTheme.panelText
        font.pixelSize: 14
        lineHeight: 1.3
        wrapMode: Text.WordWrap
    }

    PcDialog {
        id: saveDialog
        objectName: "saveDialog"
        readonly property bool drafts: root.app.saveStage === "drafts"
        dialogWidth: 480
        title: drafts ? "还有新值没写入 RAM" : "保存到 Flash"
        visible: root.app.saveStage.length > 0
        onClosed: if (root.app.saveStage.length > 0) root.app.dismissSave()

        bodyContent: [
            Body {
                text: saveDialog.drafts
                      ? "有 " + root.app.saveDraftCount + " 项新值只在界面上。保存只会存 RAM 里的值，先决定这些新值要不要。"
                      : "整份 RAM 和两张补偿表会覆盖 Flash 里的旧配置。保存期间不要断电。"
                        + (root.app.saveChanges.length > 0 ? "这次的改动：" : "")
            },
            T.ScrollView {
                id: changeScroll
                visible: !saveDialog.drafts && root.app.saveChanges.length > 0
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(200, changeList.implicitHeight)
                contentWidth: availableWidth
                Text {
                    id: changeList
                    objectName: "saveChanges"
                    width: changeScroll.availableWidth
                    text: root.app.saveChanges.map(line => "· " + line).join("\n")
                    color: PcTheme.panelText
                    font.pixelSize: 14
                    lineHeight: 1.4
                    wrapMode: Text.WordWrap
                }
            }
        ]

        footerContent: [
            Item { Layout.fillWidth: true },
            PcButton {
                objectName: "saveCancel"
                text: "取消"
                onClicked: root.app.dismissSave()
            },
            PcButton {
                objectName: "saveDropDrafts"
                visible: saveDialog.drafts
                enabled: root.app.canWriteDrafts
                text: "放弃新值"
                onClicked: root.app.dropDrafts()
            },
            PcButton {
                objectName: "saveWriteDrafts"
                visible: saveDialog.drafts
                variant: "primary"
                enabled: root.app.canWriteDrafts
                text: "先写入 RAM"
                onClicked: root.app.writeDrafts()
            },
            PcButton {
                objectName: "saveConfirm"
                visible: !saveDialog.drafts
                variant: "primary"
                enabled: root.app.canConfirmSave
                text: "确认保存"
                onClicked: root.app.confirmSave()
            }
        ]
    }

    PcDialog {
        id: closeDialog
        objectName: "closeDialog"
        readonly property bool output: root.app.closeStage === "output"
        dialogWidth: 480
        title: root.app.closeTitle
        visible: root.app.closeStage.length > 0
        onClosed: if (root.app.closeStage.length > 0) root.app.dismissClose()

        bodyContent: Body { text: root.app.closeText }

        footerContent: [
            Item { Layout.fillWidth: true },
            PcButton {
                objectName: "closeCancel"
                text: closeDialog.output ? "继续运行" : "取消"
                onClicked: root.app.dismissClose()
            },
            PcButton {
                objectName: "closeConfirm"
                variant: closeDialog.output ? "primary" : "secondary"
                text: closeDialog.output ? "停机并关闭" : "直接关闭"
                onClicked: root.app.confirmClose()
            },
            PcButton {
                objectName: "closeSaveFirst"
                visible: !closeDialog.output
                variant: "primary"
                text: "先保存"
                onClicked: root.app.saveBeforeClose()
            }
        ]
    }
}
