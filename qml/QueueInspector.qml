import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    required property var host
    required property var controller
    readonly property var api: controller.uiState
    signal optionsRequested()
    id: inspector
    signal dismiss()
    spacing: 16
    RowLayout {
        Layout.fillWidth: true
        DesktopText { host: inspector.host; text: qsTranslate("Main", "Сейчас играет"); font.pixelSize: 13; font.weight: Font.DemiBold; Layout.fillWidth: true }
        DesktopTool { host: inspector.host; symbol: "close"; text: qsTranslate("Main", "Скрыть панель"); onClicked: inspector.dismiss() }
    }
    Rectangle {
        visible: !!inspector.api.current.urn && inspector.height >= 480
        Layout.fillWidth: true; Layout.preferredHeight: Math.min(width, inspector.height * 0.34); radius: inspector.host.artworkRadius; color: (inspector.host.dark ? "#2b2b2b" : "#f0eef0"); clip: true
        DesktopGlyph { anchors.centerIn: parent; width: 36; height: 36; name: "music"; ink: (inspector.host.dark ? "#777777" : "#bbb4bb") }
        Artwork { radius: inspector.host.artworkRadius; anchors.fill: parent; source: inspector.host.cover(inspector.api.current); TapHandler { onTapped: inspector.host.openTrack(inspector.api.current, true) } }
    }
    RowLayout {
        visible: !!inspector.api.current.urn; Layout.fillWidth: true; spacing: 8
        ColumnLayout {
            Layout.fillWidth: true; spacing: 6
            DesktopText { host: inspector.host; Layout.fillWidth: true; text: inspector.api.current.title || ""; wrapMode: Text.WordWrap; maximumLineCount: 2; font.pixelSize: 18; font.weight: Font.DemiBold; lineHeight: 1.2; TapHandler { onTapped: inspector.host.openTrack(inspector.api.current, true) } }
            DesktopText { host: inspector.host; Layout.fillWidth: true; text: inspector.controller.displayArtist(inspector.api.current) || "SoundCloud"; color: inspector.host.muted; font.pixelSize: 12; TapHandler { enabled: !!inspector.api.current.user?.urn && !inspector.controller.hasSeparateArtist(inspector.api.current); onTapped: inspector.host.openProfile(inspector.api.current.user) } }
        }
        EngagementAction { host: inspector.host; item: inspector.api.current }
    }
    DesktopText { host: inspector.host; visible: !!inspector.api.current.genre; Layout.fillWidth: true; text: inspector.api.current.genre || ""; color: inspector.host.muted; font.pixelSize: 11 }
    Column {
        visible: !inspector.api.current.urn; Layout.fillWidth: true; spacing: 12; topPadding: 32; bottomPadding: 32
        DesktopGlyph { anchors.horizontalCenter: parent.horizontalCenter; name: "music"; width: 36; height: 36; ink: (inspector.host.dark ? "#777777" : "#b5afb5") }
        DesktopText { host: inspector.host; width: parent.width; text: qsTranslate("Main", "Выберите трек"); wrapMode: Text.WordWrap; horizontalAlignment: Text.AlignHCenter; font.pixelSize: 14; font.weight: Font.Medium }
        DesktopText { host: inspector.host; width: parent.width; text: qsTranslate("Main", "Включите трек в медиатеке.\nЗдесь появятся обложка и очередь."); wrapMode: Text.WordWrap; horizontalAlignment: Text.AlignHCenter; color: inspector.host.muted; font.pixelSize: 12; lineHeight: 1.4 }
    }
    Rectangle { Layout.fillWidth: true; height: 1; color: (inspector.host.dark ? "#323232" : "#eaeaec") }
    RowLayout { Layout.fillWidth: true; DesktopText { host: inspector.host; text: qsTranslate("Main", "Очередь"); font.weight: Font.DemiBold; Layout.fillWidth: true } DesktopText { host: inspector.host; text: inspector.controller.queueTracks.length; color: inspector.host.muted; font.pixelSize: 11 } DesktopTool { host: inspector.host; symbol: "menu"; text: qsTranslate("Main", "Действия с очередью"); implicitHeight: 44; implicitWidth: 44; onClicked: inspector.optionsRequested() } }
    DesktopText { host: inspector.host; visible: inspector.controller.queueTracks.length === 0; text: qsTranslate("Main", "Добавляйте треки кнопкой +"); color: inspector.host.muted; font.pixelSize: 12 }
    ListView {
        id: queueList
        objectName: "queueListView"
        property int dragFrom: -1
        property int dragTo: -1
        property bool removing: false
        property real dragY: 0
        property var dragTrack: ({})
        onDragFromChanged: dragTo = dragFrom
        Layout.fillWidth: true; Layout.fillHeight: true; Layout.minimumHeight: 64
        clip: true; model: inspector.controller.queueTracks.length; spacing: 4
        currentIndex: inspector.api.queueIndex || 0
        onCurrentIndexChanged: { if (currentIndex >= 0) positionViewAtIndex(currentIndex, ListView.Contain) }
        delegate: Rectangle {
            id: queuedTrack
            required property int index
            readonly property var modelData: inspector.controller.queueTracks[index] || ({})
            width: Math.max(0, queueList.width - queueBar.implicitWidth - 4); height: 52; radius: 6
            color: index === inspector.api.queueIndex ? inspector.host.raised : queueHover.hovered ? inspector.host.panel : "transparent"

            opacity: queueList.dragFrom === index ? 0.35 : 1
            Behavior on color { ColorAnimation { duration: inspector.host.motion * 0.6 } }
            HoverHandler { id: queueHover }
            Rectangle {
                visible: queueList.dragFrom >= 0 && queueList.dragTo === queuedTrack.index
                anchors.left: parent.left; anchors.right: parent.right
                y: queueList.dragTo > queueList.dragFrom ? parent.height - height : 0
                height: 2; color: inspector.host.accent
            }
            MouseArea {
                anchors.fill: parent; acceptedButtons: Qt.RightButton
                enabled: !queueList.removing && queueList.dragFrom < 0
                onClicked: { queueList.removing = true; removeAnimation.start() }
            }
            RowLayout {
                anchors.fill: parent; anchors.margins: 6; spacing: 8
                Item {
                    width: 34; height: 34
                    Artwork { radius: inspector.host.artworkRadius; anchors.fill: parent; source: inspector.host.cover(queuedTrack.modelData); TapHandler { onTapped: inspector.host.openTrack(queuedTrack.modelData) } }
                    DesktopTool { host: inspector.host; anchors.fill: parent; symbol: queuedTrack.index === inspector.api.queueIndex && inspector.api.playing ? "pause" : "play"; text: qsTranslate("Main", "Слушать"); onClicked: { if (queuedTrack.index === inspector.api.queueIndex) inspector.controller.togglePlayback(); else inspector.controller.playQueue(queuedTrack.index) } }
                }
                ColumnLayout {
                    Layout.fillWidth: true; spacing: 4
                    DesktopText { host: inspector.host; Layout.fillWidth: true; text: queuedTrack.modelData.title || qsTranslate("Main", "Трек"); font.pixelSize: 12; TapHandler { onTapped: inspector.host.openTrack(queuedTrack.modelData) } }
                    DesktopText { host: inspector.host; Layout.fillWidth: true; text: inspector.controller.displayArtist(queuedTrack.modelData) || ""; color: inspector.host.muted; font.pixelSize: 10 }
                }
                Item {
                    id: queueActions
                    objectName: "queueHandle" + queuedTrack.index
                    Layout.preferredWidth: 24; Layout.fillHeight: true
                    property point pointerPosition
                    function updateTarget() {
                        const pos = mapToItem(queueList.contentItem, pointerPosition.x, pointerPosition.y)
                        queueList.dragTo = Math.max(0, Math.min(queueList.count - 1, Math.floor(pos.y / 56)))
                        const viewportPos = mapToItem(queueList, pointerPosition.x, pointerPosition.y)
                        queueList.dragY = Math.max(0, Math.min(queueList.height - 52, viewportPos.y - 26))
                    }
                    DesktopGlyph { anchors.centerIn: parent; width: 16; height: 16; name: "list"; ink: inspector.host.ink }
                    MouseArea {
                        id: queueDrag
                        anchors.fill: parent
                        acceptedButtons: Qt.LeftButton
                        enabled: !queueList.removing
                        preventStealing: true
                        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                        onPressed: function(mouse) {
                            queueActions.pointerPosition = Qt.point(mouse.x, mouse.y)
                            queueList.dragTrack = queuedTrack.modelData
                            const pos = queueActions.mapToItem(queueList, mouse.x, mouse.y)
                            queueList.dragY = Math.max(0, Math.min(queueList.height - 52, pos.y - 26))
                            queueList.dragFrom = queuedTrack.index
                            queueActions.updateTarget()
                        }
                        onPositionChanged: function(mouse) {
                            if (!pressed) return
                            queueActions.pointerPosition = Qt.point(mouse.x, mouse.y)
                            queueActions.updateTarget()
                        }
                        onReleased: {
                            const from = queueList.dragFrom, to = queueList.dragTo
                            queueList.dragFrom = -1
                            if (from >= 0 && to >= 0) inspector.controller.moveQueue(from, to)
                        }
                        onCanceled: queueList.dragFrom = -1
                    }
                    Timer {
                        interval: 30; repeat: true; running: queueDrag.pressed
                        onTriggered: {
                            const pos = queueActions.mapToItem(queueList, queueActions.pointerPosition.x, queueActions.pointerPosition.y)
                            if (pos.y < 30) queueList.contentY = Math.max(queueList.originY, queueList.contentY - 8)
                            else if (pos.y > queueList.height - 30) queueList.contentY = Math.min(Math.max(queueList.originY, queueList.contentHeight - queueList.height), queueList.contentY + 8)
                            queueActions.updateTarget()
                        }
                    }
                }
            }
            ParallelAnimation {
                id: removeAnimation
                NumberAnimation { target: queuedTrack; property: "opacity"; to: 0; duration: inspector.host.motion; easing.type: Easing.InOutQuad }
                NumberAnimation { target: queuedTrack; property: "height"; to: 0; duration: inspector.host.motion; easing.type: Easing.InOutQuad }
                onFinished: { const index = queuedTrack.index; queueList.removing = false; inspector.controller.removeQueue(index) }
            }
        }
        Rectangle {
            parent: queueList
            objectName: "queueDragPreview"
            visible: queueList.dragFrom >= 0
            z: 10; x: 0; y: queueList.dragY
            width: Math.max(0, queueList.width - queueBar.implicitWidth - 4); height: 52; radius: 6
            color: inspector.host.raised

            Rectangle {
                anchors.fill: parent; radius: parent.radius
                color: Qt.alpha(inspector.host.accent, 0.12)
                border.color: Qt.alpha(inspector.host.accent, 0.3)
            }
            border.color: inspector.host.accent; border.width: 1
            Behavior on y { enabled: queueList.dragFrom >= 0; NumberAnimation { duration: Math.min(inspector.host.motion, 90); easing.type: Easing.OutCubic } }
            RowLayout {
                anchors.fill: parent; anchors.margins: 6; spacing: 8
                Artwork { radius: inspector.host.artworkRadius; width: 34; height: 34; source: inspector.host.cover(queueList.dragTrack) }
                ColumnLayout {
                    Layout.fillWidth: true; spacing: 4
                    DesktopText { host: inspector.host; Layout.fillWidth: true; text: queueList.dragTrack.title || qsTranslate("Main", "Трек"); font.pixelSize: 12 }
                    DesktopText { host: inspector.host; Layout.fillWidth: true; text: inspector.controller.displayArtist(queueList.dragTrack) || ""; color: inspector.host.muted; font.pixelSize: 10 }
                }
                DesktopGlyph { Layout.preferredWidth: 24; Layout.preferredHeight: 16; name: "list"; ink: inspector.host.ink }
            }
        }
        ScrollBar.vertical: ScrollBar { id: queueBar }
    }
}
