import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

// 标定、试转和排查三页的容器，当前是哪一页由 HardwareGuideViewModel 决定。
Item {
    id: root
    objectName: "guidePage"
    property ThemeManager theme: PcTheme
    required property HardwareGuideViewModel viewModel

    // 排查页放得下时把板图放在步骤旁边，放不下时板图占满整页。
    readonly property bool splitDetail: width >= 1040

    function syncSpinActive(): void {
        if (viewModel && viewModel.spin)
            viewModel.spin.setPageActive(visible && viewModel.activeSection === 1)
    }

    Component.onCompleted: syncSpinActive()
    onVisibleChanged: syncSpinActive()

    Connections {
        target: root.viewModel
        function onStateChanged(): void { root.syncSpinActive() }
    }

    // 资源异常兜底视图
    Column {
        visible: root.viewModel.loadError.length > 0
        anchors.fill: parent
        anchors.margins: 24
        spacing: 8

        Text {
            objectName: "title"
            text: "硬件测试引导"
            color: root.theme.titleText
            font.pixelSize: 20
            font.weight: Font.Bold
        }

        Text {
            width: parent.width
            text: "无法载入硬件测试引导：" + root.viewModel.loadError
            color: root.theme.statusDangerInk
            font.pixelSize: 14
            wrapMode: Text.WordWrap
        }
    }

    StackLayout {
        objectName: "guideWorkspace"
        visible: root.viewModel.loadError.length === 0
        anchors.fill: parent
        anchors.margins: 12
        currentIndex: root.viewModel.activeSection

        GuideCalibrationView {
            viewModel: root.viewModel.calibration
        }

        GuideSpinView {
            viewModel: root.viewModel.spin
        }

        ColumnLayout {
            spacing: 8

            Text {
                objectName: "guideSessionStatus"
                visible: root.viewModel.statusNoticeVisible
                Layout.fillWidth: true
                text: root.viewModel.statusNotice
                color: root.theme.mutedText
                font.pixelSize: 14
                wrapMode: Text.WordWrap
                T.ToolTip.visible: noticeHover.hovered && root.viewModel.statusNoticeTooltip.length > 0
                T.ToolTip.text: root.viewModel.statusNoticeTooltip
                T.ToolTip.delay: 350

                HoverHandler { id: noticeHover }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 12

                GuideLibraryView {
                    visible: root.splitDetail || !root.viewModel.detailVisible
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    guide: root.viewModel
                }

                GuideDetailView {
                    visible: root.viewModel.detailVisible
                    Layout.fillWidth: !root.splitDetail
                    Layout.fillHeight: true
                    Layout.preferredWidth: root.splitDetail ? 424 : -1
                    split: root.splitDetail
                    viewModel: root.viewModel
                }
            }
        }
    }
}
