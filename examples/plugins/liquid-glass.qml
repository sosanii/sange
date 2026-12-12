import QtQuick

// Liquid Glass for Sange — trusted QML plugin.
// All visual changes are reversible Bindings; unloading restores host values.
Item {
    id: glass
    required property var sdk
    objectName: "liquidGlassPlugin"
    width: parent ? parent.width : 0
    height: parent ? parent.height : 0

    readonly property var app: sdk.window
    readonly property var shell: sdk.find("applicationBackground")
    readonly property var navigation: sdk.find("navigationColumn")
    readonly property var inspector: sdk.find("inspectorColumn")
    readonly property var player: sdk.find("playbackDock")

    // Global palette: the existing Sange controls inherit these values.
    Binding {
        target: glass.app; property: "surface"
        value: "#cc101318"
        when: sdk.active && !!glass.app
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.app; property: "panel"
        value: "#b820252d"
        when: sdk.active && !!glass.app
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.app; property: "raised"
        value: "#8c343b46"
        when: sdk.active && !!glass.app
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.app; property: "line"
        value: "#55ffffff"
        when: sdk.active && !!glass.app
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.app; property: "ink"
        value: "#f2f5f8"
        when: sdk.active && !!glass.app
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.app; property: "muted"
        value: "#aeb7c2"
        when: sdk.active && !!glass.app
        restoreMode: Binding.RestoreBindingOrValue
    }

    // Main window and the three persistent glass surfaces.
    Binding {
        target: glass.shell; property: "color"
        value: "#cc101318"
        when: sdk.active && !!glass.shell
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.shell; property: "border.color"
        value: "#45ffffff"
        when: sdk.active && !!glass.shell
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.navigation; property: "color"
        value: "#b820252d"
        when: sdk.active && !!glass.navigation
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.navigation; property: "border.color"
        value: "#55ffffff"
        when: sdk.active && !!glass.navigation
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.inspector; property: "color"
        value: "#a91d222a"
        when: sdk.active && !!glass.inspector
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.inspector; property: "border.color"
        value: "#55ffffff"
        when: sdk.active && !!glass.inspector
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.player; property: "color"
        value: "#d01d222a"
        when: sdk.active && !!glass.player
        restoreMode: Binding.RestoreBindingOrValue
    }
    Binding {
        target: glass.player; property: "border.color"
        value: "#70ffffff"
        when: sdk.active && !!glass.player
        restoreMode: Binding.RestoreBindingOrValue
    }
}
