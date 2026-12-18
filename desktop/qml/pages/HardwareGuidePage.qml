pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

Item {
    id: root
    objectName: "guidePage"
    property ThemeManager theme: PcTheme
    required property HardwareGuideViewModel viewModel

    function syncSpinActive(): void {
        if (viewModel && viewModel.spin)
            viewModel.spin.setPageActive(visible && !viewModel.detailVisible && viewModel.activeSection === 1)
    }

    Component.onCompleted: syncSpinActive()

    onVisibleChanged: syncSpinActive()

    Connections {
        target: root.viewModel
        function onStateChanged(): void { root.syncSpinActive() }
    }

    component GuideSectionTab: T.AbstractButton {
        id: tabBtn
        property int sectionIndex: 0
        property color activeInk: root.viewModel.sectionActiveColor
        property color mutedInk: root.viewModel.sectionMutedColor
        readonly property color inkColor: checked ? activeInk : mutedInk

        implicitHeight: 32
        implicitWidth: tabContent.implicitWidth + 20
        leftPadding: 10
        rightPadding: 10
        topPadding: 0
        bottomPadding: 0
        checkable: true
        hoverEnabled: true
        enabled: !root.viewModel.navLocked
        onCheckedChanged: iconCanvas.requestPaint()
        onInkColorChanged: iconCanvas.requestPaint()

        background: Rectangle {
            color: tabBtn.hovered && tabBtn.enabled ? root.theme.tabHover : "transparent"
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: tabBtn.checked ? 2 : 0
                color: tabBtn.activeInk
            }
        }

        contentItem: RowLayout {
            id: tabContent
            spacing: 6

            Canvas {
                id: iconCanvas
                implicitWidth: 16
                implicitHeight: 16
                onPaint: {
                    const ctx = getContext("2d")
                    ctx.reset()
                    ctx.scale(16 / 24, 16 / 24)
                    ctx.strokeStyle = tabBtn.inkColor
                    ctx.lineWidth = 1.65
                    ctx.lineCap = "round"
                    ctx.lineJoin = "round"
                    ctx.beginPath()
                    if (tabBtn.sectionIndex === 0) {
                        ctx.moveTo(3, 7); ctx.lineTo(10.5, 7)
                        ctx.moveTo(15.5, 7); ctx.lineTo(21, 7)
                        ctx.moveTo(3, 17); ctx.lineTo(6.5, 17)
                        ctx.moveTo(11.5, 17); ctx.lineTo(21, 17)
                        ctx.stroke()
                        ctx.beginPath(); ctx.arc(13, 7, 2.5, 0, Math.PI * 2); ctx.stroke()
                        ctx.beginPath(); ctx.arc(9, 17, 2.5, 0, Math.PI * 2); ctx.stroke()
                    } else if (tabBtn.sectionIndex === 1) {
                        ctx.arc(12, 12, 8, -Math.PI * 0.5, Math.PI * 0.89, false)
                        ctx.moveTo(9, 2); ctx.lineTo(13, 4); ctx.lineTo(10, 7)
                        ctx.stroke()
                        ctx.beginPath(); ctx.arc(12, 12, 2.5, 0, Math.PI * 2); ctx.stroke()
                    } else {
                        ctx.moveTo(2, 12); ctx.lineTo(7, 12)
                        ctx.lineTo(10, 4); ctx.lineTo(14, 20)
                        ctx.lineTo(17, 12); ctx.lineTo(22, 12)
                        ctx.stroke()
                    }
                }
            }

            Text {
                text: tabBtn.text
                color: tabBtn.enabled
                       ? (tabBtn.checked ? root.theme.activeTabText : root.theme.panelText)
                       : root.theme.disabledText
                font.pixelSize: 13
                font.weight: tabBtn.checked ? Font.DemiBold : Font.Normal
            }
        }
    }

    // 资源异常兜底视图
    ColumnLayout {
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
            Layout.fillWidth: true
            text: "无法载入硬件测试引导：" + root.viewModel.loadError
            color: root.theme.statusDangerInk
            font.pixelSize: 14
            wrapMode: Text.WordWrap
        }

        Item { Layout.fillHeight: true }
    }

    // 正常工作区布局
    ColumnLayout {
        visible: root.viewModel.loadError.length === 0
        anchors.fill: parent
        spacing: 4

        Rectangle {
            objectName: "guideNavBar"
            Layout.fillWidth: true
            implicitHeight: 32
            color: root.theme.headerSurface

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: root.theme.panelLine
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 20
                anchors.rightMargin: 20
                spacing: 4

                GuideSectionTab {
                    objectName: "guideTabCalibration"
                    sectionIndex: 0
                    text: "标定校准"
                    checked: root.viewModel.activeSection === 0 && !root.viewModel.detailVisible
                    onClicked: root.viewModel.showSection(0)
                }
                GuideSectionTab {
                    objectName: "guideTabSpin"
                    sectionIndex: 1
                    text: "电机试转"
                    checked: root.viewModel.activeSection === 1 && !root.viewModel.detailVisible
                    onClicked: root.viewModel.showSection(1)
                }
                GuideSectionTab {
                    objectName: "guideTabDiagnose"
                    sectionIndex: 2
                    text: "故障排查"
                    checked: root.viewModel.activeSection === 2 && !root.viewModel.detailVisible
                    onClicked: root.viewModel.showSection(2)
                }

                Item { Layout.fillWidth: true }
            }
        }

        Text {
            objectName: "guideSessionStatus"
            visible: root.viewModel.statusNoticeVisible
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            text: root.viewModel.statusNotice
            color: root.theme.mutedText
            font.pixelSize: 12
            wrapMode: Text.WordWrap
            T.ToolTip.visible: noticeHover.hovered && root.viewModel.statusNoticeTooltip.length > 0
            T.ToolTip.text: root.viewModel.statusNoticeTooltip
            T.ToolTip.delay: 350

            HoverHandler { id: noticeHover }
        }

        StackLayout {
            objectName: "guideWorkspace"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: (root.width > 0 && root.width < 860) ? 12 : 16
            Layout.rightMargin: (root.width > 0 && root.width < 860) ? 12 : 16
            Layout.topMargin: 8
            Layout.bottomMargin: 8
            currentIndex: root.viewModel.detailVisible ? 3 : root.viewModel.activeSection

            GuideCalibrationView {
                theme: root.theme
                viewModel: root.viewModel.calibration
            }

            GuideSpinView {
                id: spinView
                theme: root.theme
                viewModel: root.viewModel.spin
            }

            GuideLibraryView {
                theme: root.theme
                viewModel: root.viewModel.library
            }

            GuideDetailView {
                theme: root.theme
                viewModel: root.viewModel
            }
        }
    }
}
