import QtQuick
import QtQuick.Controls

AbstractButton {
    required property var host
    InteractionFeedback {}
    id: tool
    focusPolicy: Qt.StrongFocus
    Rectangle {
        anchors.fill: parent; anchors.margins: 2; z: 100
        radius: tool.round ? height / 2 : 5; color: "transparent"
        border.width: 2; border.color: tool.primary ? tool.host.foreground(tool.host.accent) : tool.host.ink
        visible: tool.visualFocus
    }
    property string symbol: ""
    property bool active: false
    property bool primary: false
    property bool round: false
    implicitWidth: symbol ? 32 : Math.max(76, toolLabel.implicitWidth + 24)
    implicitHeight: 30
    hoverEnabled: true
    Accessible.name: text
    opacity: enabled ? 1 : 0.4
    Behavior on opacity { NumberAnimation { duration: tool.host.motion * 0.6; easing.type: Easing.OutCubic } }
    scale: down && tool.host.motion > 0 ? 0.965 : 1
    Behavior on scale { NumberAnimation { duration: tool.host.motion * (tool.down ? 0.25 : 0.65); easing.type: Easing.OutCubic } }
    background: Rectangle {
        radius: tool.round ? height / 2 : 7
        color: tool.primary ? (tool.down ? Qt.darker(tool.host.accent, 1.12) : tool.host.accent)
             : tool.down || tool.active ? tool.host.raised : tool.hovered ? tool.host.panel : "transparent"
        border.color: tool.primary || tool.symbol ? "transparent" : (tool.host.dark ? "#404040" : "#dedbde")

        Behavior on color { ColorAnimation { duration: tool.host.motion / 2 } }
    }
    contentItem: Item {
        DesktopGlyph { visible: !!tool.symbol; anchors.centerIn: parent; width: 18; height: 18; name: tool.symbol; ink: tool.primary ? tool.host.foreground(tool.host.accent) : tool.active ? tool.host.accent : tool.host.ink }
        DesktopText { host: tool.host; id: toolLabel; visible: !tool.symbol; anchors.centerIn: parent; width: Math.min(implicitWidth, tool.width - 16); text: tool.text; color: tool.primary ? tool.host.foreground(tool.host.accent) : tool.host.ink; font.pixelSize: 12; horizontalAlignment: Text.AlignHCenter }
    }
}
