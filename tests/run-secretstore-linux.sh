#!/usr/bin/env bash
# Изолированная Secret Service: пользовательская связка ключей не затрагивается.
set -eu
cd "$(dirname "$0")/.."
root="$PWD"
work=$(mktemp -d "$root/build/secretstore-test.XXXXXX")
trap 'rm -rf "$work"' EXIT
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
export XDG_RUNTIME_DIR="$work/runtime" GNOME_KEYRING_CONTROL="$work/control"
# A broken implementation must not open an unlock prompt on the real desktop.
unset DISPLAY WAYLAND_DISPLAY
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME"
mkdir -m 700 "$XDG_RUNTIME_DIR" "$GNOME_KEYRING_CONTROL"
DBUS_SESSION_BUS_ADDRESS="unix:path=$work/unavailable" "$root/build/debug/secretstore_tests" unavailable
dbus-run-session -- bash -eu -c '
    printf "%s" "fixture-keyring-password" | gnome-keyring-daemon --unlock --components=secrets --control-directory "$GNOME_KEYRING_CONTROL" >/dev/null
    "$1/build/debug/secretstore_tests" roundTrip
    export SCRIP_TEST_PRIVATE_KEYRING=1
    "$1/build/debug/secretstore_tests" saveSessionForRestart
    "$1/build/debug/secretstore_tests" restoreSessionAfterRestart
    QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QT_QUICK_CONTROLS_STYLE=Basic \
        "$1/build/debug/scrip_tests" systemStoreRestoresAccountOnStartup
    "$1/build/debug/secretstore_tests" lockedRecordIsNotMissing
' bash "$root"
