#include "soundcloud.h"
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QNetworkReply>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSysInfo>
#include <QStandardPaths>
#include <QVersionNumber>
#include <QtMath>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#ifdef Q_OS_ANDROID
#include <QJniObject>
#include <QtCore/qcoreapplication_platform.h>
#endif

void SoundCloud::checkForUpdates(bool manual) {
    if (m_state.value("updateChecking").toBool() || m_state.value("updateDownloading").toBool() || m_state.value("updateInstalling").toBool()) return;
    set("updateError", ""); set("updateManual", manual); set("updateChecking", true);
    set("updateAvailable", false); set("updateResult", sangeTr("Проверяем обновления…"));
    QNetworkRequest req(QUrl("https://api.github.com/repos/sosanii/sange/releases/latest"));
    req.setRawHeader("Accept", "application/vnd.github+json"); req.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    req.setRawHeader("User-Agent", "Sange-update-checker"); req.setTransferTimeout(15000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    auto *reply = m_network->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, manual] {
        reply->deleteLater(); set("updateChecking", false);
        auto updateFailure = [this, manual](const QString &message) {
            set("updateAvailable", false); set("updateReady", false);
            m_updateAsset = {}; m_updateDigest.clear(); m_updateVersion.clear(); m_updateExpectedSize = -1;
            m_updateReadyVersion.clear(); m_updateReadyName.clear(); m_updateReadyDigest.clear();
            if (manual) set("updateError", message); set("updateResult", sangeTr("Ошибка проверки"));
        };
        const QUrl responseUrl = reply->url();
        if (reply->error() != QNetworkReply::NoError || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200 || responseUrl.scheme() != "https" || responseUrl.host() != "api.github.com" || responseUrl.port() != -1 || !responseUrl.userInfo().isEmpty()) { updateFailure(sangeTr("Не удалось проверить обновления. Проверьте подключение к GitHub.")); return; }
        if (reply->bytesAvailable() > 1024 * 1024) { updateFailure(sangeTr("Ответ сервиса обновлений слишком велик.")); return; }
        QJsonParseError parseError; const auto doc = QJsonDocument::fromJson(reply->read(1024 * 1024), &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isObject()) { updateFailure(sangeTr("Сервис обновлений вернул некорректный ответ.")); return; }
        const auto release = doc.object(); const QString tag = release.value("tag_name").toString();
        const QString remote = tag.startsWith('v') ? tag.mid(1) : tag;
        const auto latest = QVersionNumber::fromString(remote), current = QVersionNumber::fromString(QCoreApplication::applicationVersion());
        if (latest.isNull() || current.isNull()) { updateFailure(sangeTr("Не удалось определить версии приложения.")); return; }
        const bool newerThanCurrent = QVersionNumber::compare(latest, current) > 0;
        bool sameReadyRelease = m_state.value("updateReady").toBool() && m_updateReadyVersion == remote && newerThanCurrent;
        if (!sameReadyRelease) {
            m_updatePath.clear(); m_updateReadyVersion.clear(); m_updateReadyName.clear(); m_updateReadyDigest.clear();
            set("updateReady", false);
            m_updateAsset = {}; m_updateDigest.clear(); m_updateExpectedSize = -1;
        } else {
            m_updateVersion = remote; m_updateDigest = m_updateReadyDigest;
        }
        set("latestVersion", remote); set("updateAvailable", newerThanCurrent);
        set("updateUrl", "https://github.com/sosanii/sange/releases/latest");
        if (QVersionNumber::compare(latest, current) <= 0) { set("updateResult", sangeTr("Установлена последняя версия")); return; }
        QString suffix;
#ifdef Q_OS_ANDROID
        suffix = "-Android-universal.apk";
#elif defined(Q_OS_WIN)
        suffix = "-Windows-x64.exe";
#elif defined(Q_OS_MACOS)
        suffix = "-macOS-" + QSysInfo::buildCpuArchitecture() + ".dmg";
#elif defined(Q_OS_LINUX)
        if (QFileInfo::exists("/etc/arch-release")) suffix = "-x86_64.pkg.tar.zst";
        else if (QFileInfo::exists("/etc/debian_version")) suffix = "-amd64.deb";
        else { updateFailure(sangeTr("Автообновление поддерживает Arch Linux и Debian.")); return; }
#else
        updateFailure(sangeTr("Обновление для этой платформы не поддерживается.")); return;
#endif
        bool matchingAsset = false;
        for (const auto &entry : release.value("assets").toArray()) {
            const auto asset = entry.toObject(); const QString name = asset.value("name").toString();
            if (name.endsWith(suffix)) matchingAsset = true;
            const QUrl url(asset.value("browser_download_url").toString());
            const QString digest = asset.value("digest").toString();
            const auto sizeValue = asset.value("size");
            const double size = sizeValue.toDouble(-1);
            const QString lowerDigest = digest.toLower();
            if (name.isEmpty() || QFileInfo(name).fileName() != name || name == "." || name == ".." || !name.endsWith(suffix) || sizeValue.isNull() || size <= 0 || size > 1024.0*1024*1024 || qFloor(size) != size ||
                !lowerDigest.startsWith("sha256:") || lowerDigest.size() != 71 ||
                !QRegularExpression("^sha256:[0-9a-f]{64}$").match(lowerDigest).hasMatch() ||
                url.scheme() != "https" || url.host() != "github.com" || url.port() != -1 || !url.userInfo().isEmpty() ||
                !(url.path().startsWith("/sykia/sange/releases/download/") || url.path().startsWith("/sosanii/sange/releases/download/"))) continue;
            if (sameReadyRelease && (m_updateReadyName != name || m_updateReadyDigest != lowerDigest || m_updateExpectedSize != qint64(size))) {
                m_updatePath.clear(); m_updateReadyVersion.clear(); m_updateReadyName.clear(); m_updateReadyDigest.clear();
                set("updateReady", false); sameReadyRelease = false;
            }
            m_updateAsset = asset; m_updateDigest = lowerDigest; m_updateExpectedSize = qint64(size); m_updateVersion = remote;
            set("updateResult", sangeTr("Доступна версия ") + remote); set("updateError", ""); return;
        }
        if (matchingAsset) {
            updateFailure(sangeTr("Не удалось проверить файл обновления для этой системы."));
        } else {
            set("updateAvailable", false); set("updateReady", false);
            m_updateAsset = {}; m_updateDigest.clear(); m_updateVersion.clear(); m_updateExpectedSize = -1;
            set("updateError", ""); set("updateResult", sangeTr("Обновление для этой системы пока недоступно"));
        }
    });
}

void SoundCloud::downloadUpdate() {
    if (!m_state.value("updateAvailable").toBool() || m_updateReply || m_state.value("updateDownloading").toBool() || m_state.value("updateInstalling").toBool() || m_updateAsset.isEmpty()) return;
    const QUrl url(m_updateAsset.value("browser_download_url").toString());
    if (url.scheme() != "https" || url.host() != "github.com" || url.port() != -1 || !url.userInfo().isEmpty() || !(url.path().startsWith("/sykia/sange/releases/download/") || url.path().startsWith("/sosanii/sange/releases/download/")) || m_updateVersion != m_state.value("latestVersion").toString()) { set("updateError", sangeTr("Источник или версия файла обновления не разрешены.")); return; }
    const QString dir = QStandardPaths::writableLocation(
#ifdef Q_OS_ANDROID
        QStandardPaths::AppDataLocation
#else
        QStandardPaths::CacheLocation
#endif
    ) + "/updates";
    if (!QDir().mkpath(dir)) { set("updateError", sangeTr("Не удалось создать каталог для обновления.")); return; }
    m_updatePath = dir + "/" + QFileInfo(m_updateAsset.value("name").toString()).fileName();
    m_updateFile = new QSaveFile(m_updatePath, this);
    if (!m_updateFile->open(QIODevice::WriteOnly)) { delete m_updateFile; m_updateFile = nullptr; set("updateError", sangeTr("Не удалось подготовить файл обновления.")); return; }
    m_updateHash = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);
    m_updateReceived = 0; set("updateDownloaded", 0); set("updateTotal", m_updateExpectedSize); set("updateReady", false); set("updateError", ""); set("updateDownloading", true); set("updateResult", sangeTr("Скачивание обновления…"));
    QNetworkRequest req(url); req.setTransferTimeout(60000);
    // Скачиваем исходный пакет: размер и SHA-256 в релизе относятся к его байтам.
    req.setRawHeader("Accept-Encoding", "identity");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    m_updateReply = m_network->get(req);
    connect(m_updateReply, &QNetworkReply::metaDataChanged, this, [this] {
        if (!m_updateReply) return;
        const QUrl finalUrl = m_updateReply->url();
        if (finalUrl.scheme() != "https" || finalUrl.port() != -1 || !finalUrl.userInfo().isEmpty() ||
            !(finalUrl.host() == "github.com" || finalUrl.host().endsWith(".githubusercontent.com"))) {
            set("updateError", sangeTr("Сервер перенаправил загрузку на запрещённый адрес.")); cancelUpdateDownload(); return;
        }
        // Размер промежуточного ответа перенаправления не относится к файлу обновления.
        // Само перенаправление проверяется политикой Qt; адрес и размер итогового
        // ответа проверяем при получении его метаданных.
        const int status = m_updateReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status != 200) return;
        const auto length = m_updateReply->header(QNetworkRequest::ContentLengthHeader);
        if (length.isValid()) {
            bool valid = false; const qint64 n = length.toString().toLongLong(&valid);
            // Qt обозначает неизвестный размер значением -1 (например, при chunked).
            // В этом случае проверяем реальные байты и SHA-256 после загрузки.
            if (!valid || n < -1 || n == 0 || n > 1024LL*1024*1024 || (n > 0 && m_updateExpectedSize >= 0 && n != m_updateExpectedSize)) {
                set("updateError", sangeTr("Сервер указал некорректный размер обновления.")); cancelUpdateDownload(); return;
            }
        }
    });
    connect(m_updateReply, &QNetworkReply::readyRead, this, [this] {
        if (!m_updateReply || !m_updateFile) return;
        while (m_updateReply && m_updateFile && m_updateReply->bytesAvailable() > 0) {
            const QByteArray chunk = m_updateReply->read(256 * 1024);
            if (chunk.isEmpty()) break;
            if (m_updateReceived > 1024LL*1024*1024 - chunk.size() || (m_updateExpectedSize >= 0 && chunk.size() > m_updateExpectedSize - m_updateReceived)) { set("updateError", sangeTr("Файл превышает допустимый размер.")); cancelUpdateDownload(); return; }
            qint64 written = 0;
            while (written < chunk.size()) { const qint64 n = m_updateFile->write(chunk.constData() + written, chunk.size() - written); if (n <= 0) break; written += n; }
            if (written != chunk.size()) { set("updateError", sangeTr("Не удалось записать файл обновления.")); cancelUpdateDownload(); return; }
            m_updateHash->addData(chunk); m_updateReceived += chunk.size();
        }
    });
    disconnect(&m_updateProgressTimer, nullptr, this, nullptr);
    connect(&m_updateProgressTimer, &QTimer::timeout, this, [this] {
        set("updateDownloaded", m_updateReceived); set("updateTotal", m_updateExpectedSize);
    });
    m_updateProgressTimer.start(150);
    connect(m_updateReply, &QNetworkReply::finished, this, [this] {
        auto *reply = qobject_cast<QNetworkReply *>(sender());
        if (!reply || m_updateReply != reply) return;
        m_updateProgressTimer.stop();
        if (reply && m_updateFile) {
            while (reply->bytesAvailable() > 0) {
                const QByteArray tail = reply->read(256 * 1024);
                if (tail.isEmpty() || m_updateReceived > 1024LL*1024*1024-tail.size() || (m_updateExpectedSize >= 0 && tail.size() > m_updateExpectedSize-m_updateReceived)) { set("updateError", sangeTr("Не удалось записать все данные обновления.")); break; }
                qint64 written = 0;
                while (written < tail.size()) { const qint64 n = m_updateFile->write(tail.constData() + written, tail.size() - written); if (n <= 0) break; written += n; }
                if (written != tail.size()) { set("updateError", sangeTr("Не удалось записать все данные обновления.")); break; }
                m_updateHash->addData(tail); m_updateReceived += tail.size();
            }
        }
        const int status = reply ? reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() : 0;
        const bool ok = m_state.value("updateError").toString().isEmpty() && reply && reply->error() == QNetworkReply::NoError && status == 200 && m_updateExpectedSize > 0 && m_updateReceived == m_updateExpectedSize &&
            ("sha256:" + QString::fromLatin1(m_updateHash->result().toHex()) == m_updateDigest);
        m_updateHash.reset();
        m_updateReply = nullptr;
        set("updateDownloaded", m_updateReceived); set("updateTotal", m_updateExpectedSize);
        if (!ok) {
            if (m_updateFile) { m_updateFile->cancelWriting(); delete m_updateFile; m_updateFile = nullptr; }
            set("updateDownloading", false); set("updateAvailable", true);
            if (m_state.value("updateError").toString().isEmpty()) set("updateError", reply && reply->error() != QNetworkReply::NoError ? sangeTr("Ошибка сети при скачивании обновления.") : (m_updateReceived != m_updateExpectedSize ? sangeTr("Обновление скачалось не полностью.") : sangeTr("Контрольная сумма SHA-256 не совпадает.")));
            set("updateResult", sangeTr("Ошибка или отмена скачивания")); if (reply) reply->deleteLater(); return;
        }
        const bool committed = m_updateFile && m_updateFile->commit(); delete m_updateFile; m_updateFile = nullptr;
        set("updateDownloading", false);
        if (!committed) { set("updateError", sangeTr("Не удалось сохранить проверенное обновление.")); set("updateResult", sangeTr("Ошибка сохранения файла")); }
        else { m_updateReadyVersion = m_updateVersion; m_updateReadyName = m_updateAsset.value("name").toString(); m_updateReadyDigest = m_updateDigest; set("updateReady", true); set("updateResult", sangeTr("Обновление скачано и проверено")); }
        if (reply) reply->deleteLater();
    });
}

void SoundCloud::cancelUpdateDownload() {
    if (!m_updateReply) return;
    m_updateProgressTimer.stop(); auto *reply = m_updateReply; m_updateReply = nullptr;
    disconnect(reply, nullptr, this, nullptr); reply->abort(); reply->deleteLater();
    if (m_updateFile) { m_updateFile->cancelWriting(); delete m_updateFile; m_updateFile = nullptr; }
    m_updateHash.reset();
    set("updateDownloading", false); set("updateReady", false); set("updateResult", sangeTr("Скачивание отменено")); if (m_state.value("updateError").toString().isEmpty()) set("updateError", "");
}

void SoundCloud::installUpdate() {
    if (!m_state.value("updateReady").toBool() || m_state.value("updateInstalling").toBool() || m_updateReply || m_state.value("updateChecking").toBool() || m_updateReadyVersion != m_state.value("latestVersion").toString() || m_updateReadyVersion != m_updateVersion || m_updateReadyDigest != m_updateDigest || m_updateReadyName != m_updateAsset.value("name").toString()) return;
    QFile file(m_updatePath);
    if (!file.open(QIODevice::ReadOnly) || (m_updateExpectedSize >= 0 && file.size() != m_updateExpectedSize) || file.size() <= 0 || file.size() > 1024LL*1024*1024) { set("updateReady", false); set("updateError", sangeTr("Проверенный файл обновления недоступен или повреждён.")); set("updateResult", sangeTr("Ошибка проверки файла")); return; }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) { const auto chunk = file.read(256 * 1024); if (chunk.isEmpty() && file.error() != QFile::NoError) break; hash.addData(chunk); }
    if (file.error() != QFile::NoError || !file.atEnd()) { set("updateReady", false); set("updateError", sangeTr("Не удалось полностью прочитать проверенный файл обновления.")); set("updateResult", sangeTr("Ошибка проверки файла")); return; }
    if ("sha256:" + QString::fromLatin1(hash.result().toHex()) != m_updateDigest) { set("updateReady", false); set("updateError", sangeTr("Контрольная сумма файла изменилась. Установка заблокирована.")); set("updateResult", sangeTr("Ошибка проверки файла")); return; }
    set("updateInstalling", true); set("updateResult", sangeTr("Передача системному установщику…"));
#ifdef Q_OS_ANDROID
    const jint result = QJniObject::callStaticMethod<jint>("org/scrip/app/ApkInstaller", "install", "(Landroid/content/Context;Ljava/lang/String;)I", QNativeInterface::QAndroidApplication::context().object(), QJniObject::fromString(m_updatePath).object());
    set("updateInstalling", false);
    if (result == 1) { set("updateResult", sangeTr("Разрешите установку Sange в настройках Android, затем нажмите «Установить сейчас» ещё раз.")); set("updateError", sangeTr("Нужно разрешить установку приложений из этого источника.")); }
    else if (result == 2) { set("updateResult", sangeTr("Открыт системный установщик Android. Подтвердите или отмените установку там.")); set("updateError", ""); }
    else { set("updateResult", sangeTr("Не удалось открыть системный установщик Android.")); set("updateError", sangeTr("Android не открыл системный установщик APK.")); }
#elif defined(Q_OS_WIN)
    qint64 installerPid = 0;
    if (!QProcess::startDetached(m_updatePath, {}, QFileInfo(m_updatePath).absolutePath(), &installerPid)) {
        set("updateInstalling", false); set("updateError", sangeTr("Не удалось открыть мастер установки Windows.")); set("updateResult", sangeTr("Ошибка запуска установщика"));
    } else {
        set("updateError", "");
        set("updateResult", sangeTr("Мастер установки Windows открыт. Завершите его; результат будет проверен при следующем запуске."));
        HANDLE installer = OpenProcess(SYNCHRONIZE, FALSE, DWORD(installerPid));
        if (installer) {
            auto *watcher = new QTimer(this); watcher->setInterval(500);
            connect(watcher, &QTimer::timeout, this, [this, watcher, installer] {
                if (WaitForSingleObject(installer, 0) != WAIT_OBJECT_0) return;
                watcher->stop(); watcher->deleteLater(); CloseHandle(installer);
                set("updateInstalling", false);
                set("updateResult", sangeTr("Мастер установки закрыт. Результат обновления проверится при следующем запуске."));
            });
            watcher->start();
        } else {
            set("updateResult", sangeTr("Мастер установки открыт. Завершите его; перезапустите Sange после установки или отмены."));
        }
    }
#elif defined(Q_OS_MACOS)
    const bool opened = QDesktopServices::openUrl(QUrl::fromLocalFile(m_updatePath));
    set("updateInstalling", false);
    set("updateError", opened ? QString{} : sangeTr("Не удалось открыть образ обновления macOS."));
    set("updateResult", opened ? sangeTr("Образ открыт. Завершите Sange и перенесите новую версию в Applications, затем запустите её.")
                                : sangeTr("Ошибка открытия образа обновления"));
#elif defined(Q_OS_LINUX)
    const bool arch = m_updateReadyName.endsWith(".pkg.tar.zst");
    const QFileInfo packageInfo(m_updatePath);
    if (!packageInfo.isAbsolute() || packageInfo.fileName() != m_updateReadyName ||
        (!arch && !m_updateReadyName.endsWith(".deb"))) {
        set("updateInstalling", false); set("updateReady", false);
        set("updateError", sangeTr("Формат или путь пакета обновления недопустим.")); set("updateResult", sangeTr("Ошибка проверки пакета")); return;
    }
    auto *process = new QProcess(this);
    if (!arch) { auto env = QProcessEnvironment::systemEnvironment(); env.insert("DEBIAN_FRONTEND", "noninteractive"); process->setProcessEnvironment(env); }
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError) { if (!process->property("updateTerminal").toBool()) { process->setProperty("updateTerminal", true); set("updateInstalling", false); set("updateError", sangeTr("Не удалось запустить системный установщик.")); set("updateResult", sangeTr("Ошибка передачи установщику")); process->deleteLater(); } });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this, process](int code, QProcess::ExitStatus status) { if (!process->property("updateTerminal").toBool()) { process->setProperty("updateTerminal", true); set("updateInstalling", false); if (code == 0 && status == QProcess::NormalExit) { set("updateError", ""); set("updateResult", sangeTr("Установка завершена")); } else if (code == 126 && status == QProcess::NormalExit) { set("updateError", ""); set("updateResult", sangeTr("Установка отменена пользователем.")); } else { set("updateError", sangeTr("Системный установщик не завершил установку.")); set("updateResult", sangeTr("Ошибка установки")); } process->deleteLater(); } });
    process->start("pkexec", arch ? QStringList{"pacman", "--noconfirm", "-U", "--", m_updatePath} : QStringList{"apt-get", "install", "-y", "--", m_updatePath});
#endif
}

