pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import PhaseChord

Window {
    id: rootWindow
    objectName: "workbenchWindow"
    minimumWidth: 640
    minimumHeight: 480
    width: 1280
    height: 800
    title: "PhaseChord · 电机调试工作台"
    color: PcTheme.frameBorderColor

    required property WorkbenchApp app
    required property WinFramelessHelper chrome

    Component.onCompleted: {
        chrome.registerChrome(topBar, topBar.connectionArea, topBar.maximizeButton, topBar.controlArea)
    }

    onClosing: function(close): void {
        if (!rootWindow.app.canCloseWindow()) {
            close.accepted = false
        }
    }

    Connections {
        target: rootWindow.app
        function onCloseWindowRequested(): void {
            rootWindow.close()
        }
    }

    Rectangle {
        id: rootFrame
        anchors.fill: parent
        anchors.margins: rootWindow.chrome.frameInset
        color: PcTheme.background

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            TopBar {
                id: topBar
                Layout.fillWidth: true
                app: rootWindow.app
                chrome: rootWindow.chrome
            }

            NoticeStrip {
                Layout.fillWidth: true
                app: rootWindow.app
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                NavRail {
                    Layout.fillHeight: true
                    app: rootWindow.app
                }

                // 音频、波形、档案和外观页首次打开时才实例化。
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    DevicePage {
                        anchors.fill: parent
                        visible: rootWindow.app.currentTab === WorkbenchApp.DeviceTab
                        app: rootWindow.app
                    }

                    HardwareGuidePage {
                        anchors.fill: parent
                        visible: rootWindow.app.currentTab === WorkbenchApp.CalibrationTab
                                 || rootWindow.app.currentTab === WorkbenchApp.SpinTab
                                 || rootWindow.app.currentTab === WorkbenchApp.DiagnoseTab
                        viewModel: rootWindow.app.guide
                    }

                    Loader {
                        anchors.fill: parent
                        active: rootWindow.app.tone !== null
                        visible: rootWindow.app.currentTab === WorkbenchApp.ToneTab
                        sourceComponent: Component {
                            TonePage { viewModel: rootWindow.app.tone }
                        }
                    }

                    Loader {
                        anchors.fill: parent
                        active: rootWindow.app.wave !== null
                        visible: rootWindow.app.currentTab === WorkbenchApp.WaveTab
                        sourceComponent: Component {
                            WavePage { viewModel: rootWindow.app.wave }
                        }
                    }

                    Loader {
                        anchors.fill: parent
                        active: rootWindow.app.motorProfiles !== null
                        visible: rootWindow.app.currentTab === WorkbenchApp.MotorsTab
                        sourceComponent: Component {
                            MotorProfilePage { viewModel: rootWindow.app.motorProfiles }
                        }
                    }

                    Loader {
                        anchors.fill: parent
                        active: rootWindow.app.appearanceEditor !== null
                        visible: rootWindow.app.currentTab === WorkbenchApp.AppearanceTab
                        sourceComponent: Component {
                            AppearancePage { model: rootWindow.app.appearanceEditor }
                        }
                    }
                }
            }
        }
    }

    DeviceStatusDialog {
        app: rootWindow.app
    }

    ShellDialogs {
        anchors.fill: parent
        app: rootWindow.app
    }
}
