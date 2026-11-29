# Application components

`SoundCloud` remains the QML-facing facade. Its public API, properties, signals
and state ownership are unchanged in this first extraction, so both desktop and
Android keep using the same backend. Implementation files are grouped by concern:

- `src/soundcloudqueue.cpp`: queue edits, undo, row identities, playback history,
  shuffle/repeat order and queue navigation.
- `src/soundcloudaudio.cpp`: equalizer, audio analysis/routing, output device,
  volume, playback quality settings, sleep timer, A–B loop, bookmarks and crossfade.
- `src/soundcloudupdates.cpp`: release checking, verified downloads, cancellation
  and platform-specific installation.
- `src/soundcloud.cpp`: application initialization, authentication, catalog,
  recommendations and stream playback/preloading coordination.

The application and backend tests compile the same implementation source list.
These files are translation units of the existing facade, not independent state
owners. Future extraction into services can happen one concern at a time without
changing the QML contract or duplicating player/queue state.

Desktop `qml/Main.qml` composes `QueueInspector.qml` and `UpdateSettings.qml`.
They receive the window/theme host and backend controller explicitly; queue menu
requests leave the inspector through `optionsRequested`. Existing
`AudioSettings.qml` remains shared with Android. `DesktopText.qml`,
`DesktopGlyph.qml` and `DesktopTool.qml` preserve the desktop primitives without
copying their drawing or interaction code into the extracted panels.

Moved desktop strings retain the `Main` translation context. Resource aliases are
registered in CMake for packaged builds, including Android. The Android shell
continues to use its existing mobile presentation.

For validation, build with `cmake --build --preset debug`, run the SoundCloud
suite (including queue drag/reorder and desktop screen fixtures), and run the QML
suite. Platform-specific updater branches still require their respective native
or cross-platform toolchains; a Linux debug build does not validate them.
