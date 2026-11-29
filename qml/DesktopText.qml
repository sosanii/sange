import QtQuick

Text {
    required property var host
    color: host.ink; font.pixelSize: 13; textFormat: Text.PlainText
    elide: Text.ElideRight; renderType: Text.QtRendering
}
