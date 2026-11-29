import QtQuick
import QtQuick.Controls.Basic
import QtTest
import "../../qml" as Sange

TestCase {
    id: test
    name: "KeyboardControls"
    when: windowShown
    width: 500; height: 400
    visible: true
    QtObject {
        id: mockBackend
        property var uiState: ({current: {urn: "soundcloud:tracks:1"}})
        property var queueTracks: [1, 2]
        property bool signedIn: true
        property real volumeLevel: 0.7
        property int nextCalls: 0
        property int previousCalls: 0
        property int likes: 0
        property int plays: 0
        function next() { nextCalls++ }
        function previous() { previousCalls++ }
        function like(track) { likes++ }
        function togglePlayback() { plays++ }
        function volume(value) { volumeLevel = value }
    }
    Sange.PlaybackShortcuts {
        id: shortcuts
        backend: mockBackend
        property int queueCalls: 0
        property int helpCalls: 0
        onQueueRequested: queueCalls++
        onHelpRequested: helpCalls++
    }
    TextField { id: field; width: 150 }
    QtObject {
        id: host
        property color ink: "#242426"
        property color raised: "#eeeeee"
        property color accent: "#f43756"
        property bool dark: false
        property int motion: 0
        function foreground(color) { return "white" }
    }
    Sange.SurfaceButton { id: button; host: host; y: 60; text: "Test" }
    function init() {
        mockBackend.uiState = {current: {urn: "soundcloud:tracks:1"}}
        mockBackend.queueTracks = [1, 2]; mockBackend.signedIn = true
        mockBackend.nextCalls = 0; mockBackend.previousCalls = 0; mockBackend.likes = 0; mockBackend.plays = 0
        mockBackend.volumeLevel = 0.7
        shortcuts.queueCalls = 0; shortcuts.helpCalls = 0
        field.text = ""; button.forceActiveFocus()
    }
    function test_transportAndPanels() {
        keyClick(Qt.Key_Right, Qt.ControlModifier); compare(mockBackend.nextCalls, 1)
        keyClick(Qt.Key_Left, Qt.ControlModifier); compare(mockBackend.previousCalls, 1)
        keyClick(Qt.Key_Space, Qt.ControlModifier); compare(mockBackend.plays, 1)
        keyClick(Qt.Key_L, Qt.ControlModifier); compare(mockBackend.likes, 1)
        keyClick(Qt.Key_Q, Qt.ControlModifier); compare(shortcuts.queueCalls, 1)
        keyClick(Qt.Key_F1); compare(shortcuts.helpCalls, 1)
    }
    function test_unavailableActions() {
        mockBackend.uiState = {current: {}}; mockBackend.queueTracks = []
        keyClick(Qt.Key_Right, Qt.ControlModifier); compare(mockBackend.nextCalls, 0)
        keyClick(Qt.Key_Space, Qt.ControlModifier); compare(mockBackend.plays, 0)
        keyClick(Qt.Key_L, Qt.ControlModifier); compare(mockBackend.likes, 0)
        mockBackend.uiState = {current: {urn: "soundcloud:tracks:1"}, likePending: {"soundcloud:tracks:1": true}}
        keyClick(Qt.Key_L, Qt.ControlModifier); compare(mockBackend.likes, 0)
        mockBackend.uiState = {current: {urn: "soundcloud:tracks:1"}}; mockBackend.signedIn = false
        keyClick(Qt.Key_L, Qt.ControlModifier); compare(mockBackend.likes, 0)
    }
    function test_volumeBounds() {
        keyClick(Qt.Key_Up, Qt.ControlModifier); verify(Math.abs(mockBackend.volumeLevel - 0.75) < 0.001)
        mockBackend.volumeLevel = 0.99
        keyClick(Qt.Key_Up, Qt.ControlModifier); compare(mockBackend.volumeLevel, 1)
        mockBackend.volumeLevel = 0.01
        keyClick(Qt.Key_Down, Qt.ControlModifier); compare(mockBackend.volumeLevel, 0)
    }
    function test_typing() {
        field.forceActiveFocus()
        keyClick(Qt.Key_L); keyClick(Qt.Key_Q); keyClick(Qt.Key_Space)
        compare(field.text, "lq "); compare(mockBackend.likes, 0); compare(shortcuts.queueCalls, 0); compare(mockBackend.plays, 0)
        field.text = "hello world"; field.cursorPosition = 0
        keyClick(Qt.Key_Right, Qt.ControlModifier)
        compare(field.cursorPosition, 6); compare(mockBackend.nextCalls, 0)
    }
    function test_focusRing() {
        field.forceActiveFocus()
        keyClick(Qt.Key_Tab)
        verify(button.activeFocus)
        verify(button.visualFocus)
        verify(findChild(button, "keyboardFocusRing").visible)
        field.forceActiveFocus()
        verify(!findChild(button, "keyboardFocusRing").visible)
    }
}
