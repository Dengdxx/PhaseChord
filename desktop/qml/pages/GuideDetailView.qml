pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as T
import QtQuick.Layouts
import PhaseChord

Item {
    id: root
    objectName: "guideDetailView"
    property ThemeManager theme: PcTheme
    required property HardwareGuideViewModel viewModel

    readonly property bool narrow: width > 0 && width < 860
    readonly property int sideMargin: narrow ? 12 : 16
    readonly property int maxContentWidth: 960
    readonly property bool boardLocated: root.viewModel.hasScene && !root.viewModel.wrongFace

    Flickable {
        anchors.fill: parent
        contentWidth: width
        contentHeight: detailCol.implicitHeight + 24
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        T.ScrollBar.vertical: T.ScrollBar {}

        ColumnLayout {
            id: detailCol
            x: Math.max(root.sideMargin, (root.width - Math.min(root.maxContentWidth, root.width - 2 * root.sideMargin)) * 0.5)
            y: 4
            width: Math.min(root.maxContentWidth, Math.max(240, root.width - 2 * root.sideMargin))
            spacing: 14

            // 返回栏 + 任务标题 + 测项下拉框
            RowLayout {
                Layout.fillWidth: true
                spacing: 16

                PcButton {
                    objectName: "guideBack"
                    theme: root.theme
                    Layout.alignment: Qt.AlignTop
                    text: "← 返回"
                    onClicked: root.viewModel.goBack()
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 3

                    Text {
                        objectName: "muted"
                        Layout.fillWidth: true
                        text: root.viewModel.regionTitle
                        color: root.theme.mutedText
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                        T.ToolTip.visible: regionHover.hovered && root.viewModel.regionTooltip.length > 0
                        T.ToolTip.text: root.viewModel.regionTooltip
                        T.ToolTip.delay: 350
                        HoverHandler { id: regionHover }
                    }

                    Text {
                        objectName: "guideTaskTitle"
                        Layout.fillWidth: true
                        text: root.viewModel.taskTitle
                        color: root.theme.titleText
                        font.pixelSize: 18
                        font.weight: Font.Bold
                        wrapMode: Text.WordWrap
                    }
                }

                Text {
                    visible: root.viewModel.measurementsVisible
                    text: "测项"
                    color: root.theme.mutedText
                    font.pixelSize: 13
                }

                PcComboBox {
                    id: measurementsCombo
                    objectName: "guideMeasurements"
                    theme: root.theme
                    visible: root.viewModel.measurementsVisible
                    enabled: !root.viewModel.navLocked
                    Layout.minimumWidth: 160
                    Layout.maximumWidth: 320
                    model: root.viewModel.measurementOptions
                    currentIndex: root.viewModel.selectedMeasurementIndex
                    onActivated: function(idx: int): void {
                        root.viewModel.selectMeasurementIndex(idx)
                    }

                    Connections {
                        target: root.viewModel
                        function onStateChanged(): void {
                            if (measurementsCombo.currentIndex !== root.viewModel.selectedMeasurementIndex)
                                measurementsCombo.currentIndex = root.viewModel.selectedMeasurementIndex
                        }
                    }
                }
            }

            // 只读测点定位与检查指导卡片
            PcCard {
                theme: root.theme
                headerVisible: false
                padding: 16
                Layout.fillWidth: true

                cardContent: [
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Text {
                            text: root.viewModel.methodHeading
                            color: root.theme.panelText
                            font.pixelSize: 15
                            font.weight: Font.DemiBold
                        }

                        Item { Layout.fillWidth: true }

                        PcButton {
                            objectName: "guideReferenceToggle"
                            theme: root.theme
                            visible: root.viewModel.referenceToggleVisible
                            checkable: true
                            checked: root.viewModel.referenceToggleChecked
                            activeState: checked
                            text: "查看参考板图"
                            onClicked: root.viewModel.setReferenceToggleChecked(!root.viewModel.referenceToggleChecked)
                        }
                    },

                    Text {
                        objectName: "guideTaskContext"
                        visible: root.viewModel.taskContextVisible
                        Layout.fillWidth: true
                        text: root.viewModel.taskContext
                        color: root.theme.panelText
                        font.pixelSize: 13
                        wrapMode: Text.WordWrap
                    },

                    Text {
                        objectName: "guideMeasurementDescription"
                        visible: root.viewModel.measurementDescriptionVisible
                        Layout.fillWidth: true
                        text: root.viewModel.measurementDescription
                        color: root.theme.panelText
                        font.pixelSize: 13
                        wrapMode: Text.WordWrap
                    },

                    // 只读工程板图区
                    Rectangle {
                        objectName: "guideBoardBox"
                        visible: root.viewModel.boardVisible
                        Layout.fillWidth: true
                        implicitHeight: boardCol.implicitHeight
                        radius: 8
                        color: root.theme.subtleBackground
                        border.width: 1
                        border.color: root.theme.panelLine

                        ColumnLayout {
                            id: boardCol
                            anchors.fill: parent
                            spacing: 0

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.margins: 8
                                spacing: 6

                                Text {
                                    objectName: "guideBoardTag"
                                    Layout.fillWidth: true
                                    text: root.viewModel.boardTag
                                    color: root.theme.panelText
                                    font.pixelSize: 13
                                    elide: Text.ElideRight
                                }

                                PcButton {
                                    objectName: "guideFaceFront"
                                    theme: root.theme
                                    text: "正面"
                                    checkable: true
                                    checked: root.viewModel.displayFace === 0
                                    activeState: checked
                                    onClicked: root.viewModel.setDisplayFace(0)
                                }

                                PcButton {
                                    objectName: "guideFaceBack"
                                    theme: root.theme
                                    text: "背面"
                                    checkable: true
                                    checked: root.viewModel.displayFace === 1
                                    activeState: checked
                                    onClicked: root.viewModel.setDisplayFace(1)
                                }

                                PcButton {
                                    objectName: "guideZoomOut"
                                    theme: root.theme
                                    visible: root.boardLocated && !root.viewModel.overview
                                    text: "查看整板"
                                    checkable: true
                                    checked: root.viewModel.overview
                                    activeState: checked
                                    Accessible.name: "整板视角"
                                    tooltipText: "整板视角"
                                    onClicked: root.viewModel.setOverview(true)
                                }

                                PcButton {
                                    objectName: "guideZoomIn"
                                    theme: root.theme
                                    visible: root.boardLocated && root.viewModel.overview
                                    text: "查看局部"
                                    checkable: true
                                    checked: !root.viewModel.overview
                                    activeState: checked
                                    Accessible.name: "局部视角"
                                    tooltipText: "局部放大"
                                    onClicked: root.viewModel.setOverview(false)
                                }
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 0

                                PcbBoardItem {
                                    id: boardItem
                                    objectName: "guideDetail"
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 69
                                    Layout.preferredHeight: root.viewModel.overview ? 276 : 246
                                    faceAsset: root.viewModel.faceAsset
                                    faceSize: root.viewModel.faceSize
                                    overview: root.viewModel.overview
                                    wrongFace: root.viewModel.wrongFace
                                    hasScene: root.viewModel.hasScene
                                    precise: root.viewModel.precise
                                    roi: root.viewModel.roi
                                    localView: root.viewModel.localView
                                    padding: root.viewModel.padding
                                    redPoint: root.viewModel.redPoint
                                    redLabel: root.viewModel.redLabel
                                    blackPoint: root.viewModel.blackPoint
                                    blackLabel: root.viewModel.blackLabel
                                    fallbackTextColor: root.theme.mutedText
                                    Accessible.name: "板卡局部与探头位置"
                                    Accessible.description: root.viewModel.boardAccessibleDescription
                                }

                                Item {
                                    visible: root.boardLocated && !root.viewModel.overview && boardItem.hasImage
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 31
                                    Layout.preferredHeight: boardItem.Layout.preferredHeight

                                    PcbMinimapItem {
                                        objectName: "guideMinimap"
                                        anchors.fill: parent
                                        faceAsset: root.viewModel.faceAsset
                                        faceSize: root.viewModel.faceSize
                                        hasScene: root.viewModel.hasScene
                                        precise: root.viewModel.precise
                                        roi: root.viewModel.roi
                                        borderColor: root.viewModel.minimapBorderColor
                                        backgroundColor: root.theme.subtleBackground
                                        Accessible.name: "整板缩略导航"
                                        Accessible.description: root.viewModel.activeFaceLabel
                                        T.ToolTip.visible: miniHover.hovered
                                        T.ToolTip.text: "点击切换整板与局部视图"
                                        T.ToolTip.delay: 350
                                        onClicked: root.viewModel.toggleOverview()

                                        HoverHandler {
                                            id: miniHover
                                            cursorShape: Qt.PointingHandCursor
                                        }

                                        Text {
                                            objectName: "guideActiveFace"
                                            x: 8
                                            y: 4
                                            text: root.viewModel.activeFaceLabel
                                            color: root.theme.panelText
                                            font.pixelSize: 11
                                        }
                                    }
                                }
                            }

                            Text {
                                objectName: "guideNotice"
                                Layout.fillWidth: true
                                Layout.margins: 8
                                text: root.viewModel.boardNotice
                                color: root.theme.mutedText
                                font.pixelSize: 12
                                wrapMode: Text.WordWrap
                            }
                        }
                    },

                    // 红黑表笔文字卡片
                    Rectangle {
                        objectName: "guideProbeCard"
                        visible: root.viewModel.probeVisible
                        Layout.fillWidth: true
                        implicitHeight: probeRow.implicitHeight + 16
                        radius: 6
                        color: root.theme.subtleBackground
                        border.width: 1
                        border.color: root.theme.panelLine

                        RowLayout {
                            id: probeRow
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 12
                            anchors.topMargin: 8
                            anchors.bottomMargin: 8
                            spacing: 8

                            ColumnLayout {
                                Layout.preferredWidth: 4
                                Layout.fillHeight: true
                                spacing: 2

                                Rectangle {
                                    Layout.preferredWidth: 4
                                    Layout.fillHeight: true
                                    Layout.minimumHeight: 6
                                    radius: 2
                                    color: "#c84b42"
                                }

                                Rectangle {
                                    Layout.preferredWidth: 4
                                    Layout.fillHeight: true
                                    Layout.minimumHeight: 6
                                    radius: 2
                                    color: "#2b302c"
                                }
                            }

                            Text {
                                objectName: "guideProbeDetails"
                                Layout.fillWidth: true
                                text: root.viewModel.probeDetails
                                color: root.theme.panelText
                                font.pixelSize: 13
                                wrapMode: Text.WordWrap
                            }
                        }
                    },

                    Text {
                        objectName: "guideInstructions"
                        Layout.fillWidth: true
                        text: root.viewModel.instructions
                        color: root.theme.panelText
                        font.pixelSize: 13
                        wrapMode: Text.WordWrap
                    },

                    Rectangle {
                        objectName: "guideSubtleBox"
                        visible: root.viewModel.referenceInfoVisible
                        Layout.fillWidth: true
                        implicitHeight: refInfoText.implicitHeight + 20
                        radius: 6
                        color: root.theme.subtleBackground
                        border.width: 1
                        border.color: root.theme.panelLine

                        Text {
                            id: refInfoText
                            objectName: "guideReferenceInfo"
                            anchors.fill: parent
                            anchors.leftMargin: 12
                            anchors.rightMargin: 12
                            anchors.topMargin: 10
                            anchors.bottomMargin: 10
                            text: root.viewModel.referenceInfo
                            color: root.theme.mutedText
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                        }
                    }
                ]
            }
        }
    }
}
