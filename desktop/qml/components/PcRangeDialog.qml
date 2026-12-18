pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import PhaseChord

PcDialog {
    id: root
    title: "手动设置量程"
    dialogWidth: 500

    // 每个元素结构: { label: string, minText: string, maxText: string }
    property var axesModel: []
    property string errorText: ""

    signal applyRequested(var pairs)

    function openWithAxes(axes: var): void {
        var list = []
        for (var i = 0; i < axes.length; ++i) {
            list.push({
                label: String(axes[i].label),
                minText: Number(axes[i].minimum).toPrecision(7).replace(/\.?0+$/, ""),
                maxText: Number(axes[i].maximum).toPrecision(7).replace(/\.?0+$/, "")
            })
        }
        axesModel = list
        errorText = ""
        open()
    }

    bodyContent: [
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 8

            Repeater {
                model: root.axesModel
                delegate: RowLayout {
                    id: axisRow
                    required property int index
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 8

                    Text {
                        text: String(axisRow.modelData.label)
                        color: root.theme.headingText
                        font.pixelSize: 13
                        Layout.preferredWidth: 165
                        elide: Text.ElideRight
                    }

                    PcTextField {
                        theme: root.theme
                        Layout.fillWidth: true
                        text: String(axisRow.modelData.minText)
                        fontFamily: "Consolas"
                        fontSize: 13
                        accessibleName: String(axisRow.modelData.label) + " 下限"
                        onTextEdited: function(t: string): void {
                            root.axesModel[axisRow.index].minText = t
                        }
                    }

                    Text {
                        text: "～"
                        color: root.theme.mutedText
                    }

                    PcTextField {
                        theme: root.theme
                        Layout.fillWidth: true
                        text: String(axisRow.modelData.maxText)
                        fontFamily: "Consolas"
                        fontSize: 13
                        accessibleName: String(axisRow.modelData.label) + " 上限"
                        onTextEdited: function(t: string): void {
                            root.axesModel[axisRow.index].maxText = t
                        }
                    }
                }
            }

            Text {
                visible: root.errorText.length > 0
                text: root.errorText
                color: root.theme.statusDangerInk
                font.pixelSize: 13
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }
        }
    ]

    footerContent: [
        Item { Layout.fillWidth: true },
        PcButton {
            theme: root.theme
            text: "取消"
            onClicked: root.close()
        },
        PcButton {
            theme: root.theme
            variant: "primary"
            text: "应用"
            onClicked: {
                var parsed = []
                for (var i = 0; i < root.axesModel.length; ++i) {
                    var item = root.axesModel[i]
                    var lo = Number(String(item.minText).trim())
                    var hi = Number(String(item.maxText).trim())
                    if (String(item.minText).trim().length === 0 ||
                        String(item.maxText).trim().length === 0 ||
                        !Number.isFinite(lo) || !Number.isFinite(hi)) {
                        root.errorText = item.label + "：请输入有效有限数字。"
                        return
                    }
                    if (!(lo < hi)) {
                        root.errorText = item.label + "：下限必须小于上限。"
                        return
                    }
                    parsed.push({ minimum: lo, maximum: hi })
                }
                root.errorText = ""
                root.applyRequested(parsed)
                root.close()
            }
        }
    ]
}
