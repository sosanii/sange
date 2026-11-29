import QtQuick
import QtQuick.Controls.Basic

Column {
    id: help
    required property var host
    required property var bindings
    spacing: 16
    Label {
        width: parent.width
        text: qsTr("Сочетания работают в окне Sange, в том числе с внешней клавиатурой на Android.")
        color: help.host.muted; wrapMode: Text.Wrap
    }
    Repeater {
        model: help.bindings.concat([
            {key: "Tab / Shift+Tab", label: qsTr("Перейти к следующему / предыдущему элементу")},
            {key: "Space", label: qsTr("Нажать выделенную кнопку")}
        ])
        Row {
            required property var modelData
            width: help.width; spacing: 12
            Label { width: Math.min(160, help.width * 0.45); text: modelData.key; color: help.host.ink; font.bold: true; wrapMode: Text.Wrap }
            Label { width: parent.width - parent.spacing - Math.min(160, help.width * 0.45); text: modelData.label; color: help.host.ink; wrapMode: Text.Wrap }
        }
    }
}
