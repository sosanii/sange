import QtQuick

Item {
    id: shortcuts
    required property var backend
    readonly property var current: backend.uiState.current || ({})
    readonly property var bindings: [
        {key: "Ctrl+Space", label: qsTr("Воспроизведение / пауза")},
        {key: "Ctrl+Right", label: qsTr("Следующий трек")},
        {key: "Ctrl+Left", label: qsTr("Предыдущий трек")},
        {key: "Ctrl+L", label: qsTr("Лайк текущего трека")},
        {key: "Ctrl+Q", label: qsTr("Показать / скрыть очередь")},
        {key: "Ctrl+Up", label: qsTr("Громче на 5%")},
        {key: "Ctrl+Down", label: qsTr("Тише на 5%")},
        {key: "F1", label: qsTr("Сочетания клавиш")}
    ]
    signal queueRequested()
    signal helpRequested()
    function changeVolume(delta) {
        backend.volume(Math.max(0, Math.min(1, backend.volumeLevel + delta)))
    }
    Shortcut { sequence: shortcuts.bindings[0].key; autoRepeat: false; enabled: !!shortcuts.current.urn; onActivated: shortcuts.backend.togglePlayback() }
    Shortcut { sequence: shortcuts.bindings[1].key; autoRepeat: false; enabled: !!shortcuts.backend.queueTracks?.length; onActivated: shortcuts.backend.next() }
    Shortcut { sequence: shortcuts.bindings[2].key; autoRepeat: false; enabled: !!shortcuts.backend.queueTracks?.length; onActivated: shortcuts.backend.previous() }
    Shortcut { sequence: shortcuts.bindings[3].key; autoRepeat: false; enabled: !!shortcuts.current.urn && shortcuts.backend.signedIn && !shortcuts.backend.uiState.likePending?.[shortcuts.current.urn]; onActivated: shortcuts.backend.like(shortcuts.current) }
    Shortcut { sequence: shortcuts.bindings[4].key; autoRepeat: false; onActivated: shortcuts.queueRequested() }
    Shortcut { sequence: shortcuts.bindings[5].key; onActivated: shortcuts.changeVolume(0.05) }
    Shortcut { sequence: shortcuts.bindings[6].key; onActivated: shortcuts.changeVolume(-0.05) }
    Shortcut { sequence: shortcuts.bindings[7].key; autoRepeat: false; onActivated: shortcuts.helpRequested() }
}
