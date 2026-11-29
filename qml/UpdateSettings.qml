import QtQuick
import QtQuick.Controls

Column {
    id: panel
    required property var host
    required property var controller
    readonly property var api: controller.uiState
    spacing: 12
    DesktopText {
        host: panel.host
        text: qsTranslate("Main", "Версия ") + Qt.application.version
        color: panel.host.muted
    }
    DesktopText {
        host: panel.host
        text: panel.api.updateError || panel.api.updateResult || (panel.api.updateAvailable ? qsTranslate("Main", "Доступна версия ") + panel.api.latestVersion : qsTranslate("Main", "Проверка ещё не выполнялась"))
        color: panel.api.updateError ? "#a22c39" : panel.api.updateAvailable ? panel.host.accent : panel.host.muted
        width: parent.width
        wrapMode: Text.WordWrap
    }
    DesktopText {
        host: panel.host
        visible: !!panel.api.updateDownloading
        text: panel.api.updateTotal > 0 ? (Number(panel.api.updateDownloaded / 1048576).toFixed(1) + qsTranslate("Main", " МБ / ") + Number(panel.api.updateTotal / 1048576).toFixed(1) + qsTranslate("Main", " МБ · ") + Math.floor(100 * panel.api.updateDownloaded / panel.api.updateTotal) + "%") : (panel.api.updateDownloaded + qsTranslate("Main", " байт скачано"))
        color: panel.host.muted
    }
    ProgressBar {
        visible: !!panel.api.updateDownloading
        width: parent.width
        indeterminate: !(panel.api.updateTotal > 0)
        from: 0
        to: 100
        value: panel.api.updateTotal > 0 ? 100 * panel.api.updateDownloaded / panel.api.updateTotal : 0
    }
    DesktopTool {
        host: panel.host
        text: qsTranslate("Main", "Проверить обновления")
        visible: !panel.api.updateChecking && !panel.api.updateDownloading && !panel.api.updateInstalling && !panel.api.updateReady
        enabled: !panel.api.updateChecking
        onClicked: panel.controller.checkForUpdates(true)
    }
    DesktopTool {
        host: panel.host
        text: qsTranslate("Main", "Скачать обновление")
        visible: !!panel.api.updateAvailable && !panel.api.updateDownloading && !panel.api.updateReady && !panel.api.updateInstalling
        onClicked: panel.controller.downloadUpdate()
    }
    DesktopTool {
        host: panel.host
        text: qsTranslate("Main", "Отмена")
        visible: !!panel.api.updateDownloading
        onClicked: panel.controller.cancelUpdateDownload()
    }
    DesktopTool {
        host: panel.host
        text: qsTranslate("Main", "Установить сейчас")
        visible: !!panel.api.updateReady && !panel.api.updateInstalling
        onClicked: panel.controller.installUpdate()
    }
    DesktopText {
        host: panel.host
        text: qsTranslate("Main", "Независимый клиент SoundCloud")
        color: panel.host.muted
    }
}
