import QtQuick
import QtQuick.Controls.Basic
import QtTest
import "../../qml" as Scrip

TestCase {
    id: test
    name: "PreviewSetting"
    when: windowShown
    visible: true
    width: 360; height: 700
    QtObject {
        id: audioState
        property bool hidePreviewTracks: false
    }
    QtObject {
        id: mockController
        function setHidePreviewTracks(enabled) { audioState.hidePreviewTracks = enabled }
    }
    Scrip.AudioSettings {
        id: settings
        width: parent.width
        audio: audioState; controller: mockController
        ink: "white"; muted: "gray"; accent: "orange"
    }
    function test_toggle() {
        const toggle = findChild(settings, "hidePreviewTracksControl")
        verify(toggle)
        compare(toggle.checked, false)
        mouseClick(toggle)
        compare(audioState.hidePreviewTracks, true)
        compare(toggle.checked, true)
        mouseClick(toggle)
        compare(audioState.hidePreviewTracks, false)
    }
}
