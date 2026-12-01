import QtQuick
import QtQuick.Controls.Basic
import QtTest
import "../../qml" as Scrip

TestCase {
    id: test
    name: "PreviewSetting"
    when: windowShown
    visible: true
    width: 560; height: 700
    property int panelWidth: 360
    QtObject {
        id: audioState
        property bool hidePreviewTracks: false
    }
    QtObject {
        id: mockController
        property bool equalizerAvailable: true
        property bool equalizerPermitted: true
        property bool equalizerEnabled: true
        property string equalizerError: ""
        property real equalizerHeadroom: -3
        property var equalizerGains: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
        property var equalizerFrequencies: [60, 250, 1000, 4000, 12000, 32, 125, 500, 2000, 8000]
        property var equalizerResponse: [-2, 0, -3]
        function setEqualizerGain(index, value) {
            const updated = equalizerGains.slice()
            updated[index] = value
            equalizerGains = updated
        }
        function setHidePreviewTracks(enabled) { audioState.hidePreviewTracks = enabled }
    }
    Scrip.AudioSettings {
        id: settings
        width: test.panelWidth
        audio: audioState; controller: mockController
        ink: "white"; muted: "gray"; accent: "orange"
    }
    function test_equalizerBandsFitAndRespond() {
        settings.expanded = true
        for (const width of [320, 520]) {
            test.panelWidth = width
            const layout = findChild(settings, "equalizerSliders")
            verify(layout)
            tryCompare(layout, "columns", width === 320 ? 5 : 10)
            const graph = findChild(settings, "equalizerResponseGraph")
            verify(graph.visible)
            const bass = findChild(settings, "equalizerBand32")
            const treble = findChild(settings, "equalizerBand12000")
            verify(bass.visible && treble.visible)
            const treblePosition = treble.mapToItem(settings, treble.width, treble.height)
            verify(treblePosition.x <= settings.width)
            bass.forceActiveFocus()
            keyClick(Qt.Key_Up)
            compare(mockController.equalizerGains[5], bass.value)
            verify(bass.value > 0)
        }
        test.panelWidth = 360
        settings.expanded = false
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
