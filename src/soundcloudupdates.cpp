#include "soundcloud.h"
#include "diagnostics.h"
#include "updategithub.h"
#include <QSettings>
#include <QScopeGuard>
#include <QDateTime>
#include <QElapsedTimer>
#include <QStorageInfo>
#include <QThread>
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
    const auto now = QDateTime::currentDateTimeUtc();
    QSettings settings;
    if (!manual && !settings.value("updates/automaticCheck", true).toBool()) return;
    if (now < m_updateRetryAfter) {
        if (manual) set("updateError", sangeTr("GitHub ограничил частоту проверок. Попробуйте позже."));
        return;
    }
    set("updateError", "");
    set("updateErrorCode", "");
    set("updateManual", manual);
    set("updateChecking", true);
    set("updateResult", sangeTr("Проверяем обновления…"));
    constexpr qsizetype limit = 1024 * 1024;
    const auto cache = settings.value("updates/github1401217473").toMap();
    const QByteArray cached = cache.value("response").toByteArray();
    QNetworkRequest req(UpdateGitHub::latest);
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    req.setRawHeader("User-Agent", "Sange-update-checker");
    req.setTransferTimeout(15000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    const QByteArray etag = cache.value("etag").toByteArray();
    const auto cacheAge = cache.value("confirmed").toDateTime().secsTo(now);
    const bool conditional = cache.value("confirmed").toDateTime().isValid()
        && cacheAge >= 0 && cacheAge < 86400 && cached.size() <= limit && !cached.isEmpty()
        && !etag.isEmpty() && etag.size() <= 256 && !etag.contains('\r') && !etag.contains('\n');
    if (conditional)
        req.setRawHeader("If-None-Match", etag);
    auto *reply = m_network->get(req);
    reply->setReadBufferSize(limit + 1);
    const auto response = std::make_shared<QByteArray>();
    const auto read = [reply, response] {
        if (response->size() > limit || reply->bytesAvailable() == 0) return;
        response->append(reply->read(limit + 1 - response->size()));
        if (response->size() > limit && !reply->isFinished()) reply->abort();
    };
    connect(reply, &QNetworkReply::readyRead, this, read);
    QTimer::singleShot(30000, reply, [reply] { if (!reply->isFinished()) reply->abort(); });
    connect(reply, &QNetworkReply::finished, this, [this, reply, manual, conditional, cached, response, read] {
        disconnect(reply, nullptr, this, nullptr);
        read();
        reply->deleteLater();
        // Keep the check in progress until all release state has been published.
        const auto finish = qScopeGuard([this] { set("updateChecking", false); });
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto now = QDateTime::currentDateTimeUtc();
        const QString checkedAt = now.toString(Qt::ISODate);
        QSettings().setValue("updates/lastCheck", checkedAt);
        set("updateLastCheck", checkedAt);
        const auto updateFailure = [this, manual, status](const QString &code, const QString &message) {
            Diagnostics::record(QStringLiteral("update.discovery code=%1 http=%2").arg(code).arg(status));
            set("updateErrorCode", code);
            if (manual) set("updateError", message);
            set("updateResult", message);
        };
        if (response->size() > limit) {
            updateFailure("metadata_size", sangeTr("Ответ сервиса обновлений слишком велик.")); return;
        }
        if (status == 429 || (status == 403 && (reply->rawHeader("X-RateLimit-Remaining") == "0" || reply->hasRawHeader("Retry-After")))) {
            const qint64 retry = reply->rawHeader("Retry-After").toLongLong();
            const qint64 epoch = now.toSecsSinceEpoch();
            const qint64 resetAt = reply->rawHeader("X-RateLimit-Reset").toLongLong();
            const qint64 resetDelay = resetAt > epoch ? resetAt - epoch : 0;
            m_updateRetryAfter = now.addSecs(qBound(qint64{60}, qMax(retry, resetDelay), qint64{86400}));
            updateFailure("rate_limited", sangeTr("GitHub ограничил частоту проверок. Попробуйте позже.")); return;
        }
        if (reply->url() != UpdateGitHub::latest || reply->error() != QNetworkReply::NoError
            || (status != 200 && !(status == 304 && conditional))) {
            updateFailure("discovery_http", sangeTr("Не удалось проверить обновления. Проверьте подключение к GitHub.")); return;
        }
        const auto release = QJsonDocument::fromJson(status == 304 ? cached : *response).object();
        const QString repository = UpdateGitHub::releaseRepository(QUrl(release.value("url").toString()));
        const QString tag = release.value("tag_name").toString();
        const QString remote = tag.mid(1);
        const auto latest = UpdateGitHub::stableVersion(remote);
        const auto current = UpdateGitHub::stableVersion(QCoreApplication::applicationVersion());
        if (repository.isEmpty() || !tag.startsWith('v') || latest.isNull() || current.isNull()
            || release.value("draft") != QJsonValue(false) || release.value("prerelease") != QJsonValue(false)
            || !release.value("assets").isArray()) {
            updateFailure("metadata_invalid", sangeTr("Сервис обновлений вернул некорректный ответ.")); return;
        }
        if (status == 200) {
            QSettings().setValue("updates/github1401217473", QVariantMap{
                {"response", *response}, {"etag", reply->rawHeader("ETag")}, {"confirmed", now}});
        }
        set("updateUrl", "https://github.com/" + repository + "/releases/latest");
        set("updateNotes", release.value("body").toString().left(16000));
        const bool newerThanCurrent = QVersionNumber::compare(latest, current) > 0;
        bool sameReadyRelease = m_state.value("updateReady").toBool() && m_updateReadyVersion == remote && newerThanCurrent;
        if (!sameReadyRelease) {
            m_updatePath.clear(); m_updateReadyVersion.clear(); m_updateReadyName.clear(); m_updateReadyDigest.clear();
            set("updateReady", false);
            m_updateAsset = {}; m_updateDigest.clear(); m_updateExpectedSize = -1;
        } else {
            m_updateVersion = remote; m_updateDigest = m_updateReadyDigest;
        }
        set("latestVersion", remote); set("updateAvailable", false);
        if (QVersionNumber::compare(latest, current) <= 0) { set("updateResult", sangeTr("Установлена последняя версия")); return; }
        const QString arch = QSysInfo::buildCpuArchitecture();
#if defined(Q_OS_MACOS) || defined(Q_OS_ANDROID)
        if (arch != "x86_64" && arch != "arm64" && arch != "arm") {
            updateFailure("architecture_unsupported", sangeTr("Архитектура приложения не поддерживается.")); return;
        }
#elif defined(Q_OS_WIN) || defined(Q_OS_LINUX)
        if (arch != "x86_64") {
            updateFailure("architecture_unsupported", sangeTr("Для этой архитектуры пакет недоступен.")); return;
        }
#endif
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
        else { updateFailure("platform_unsupported", sangeTr("Автообновление поддерживает Arch Linux и Debian.")); return; }
#else
        updateFailure("platform_unsupported", sangeTr("Обновление для этой платформы не поддерживается.")); return;
#endif
        QJsonObject selected;
        int matchingAssets = 0;
        for (const auto &entry : release.value("assets").toArray()) {
            const auto asset = entry.toObject(); const QString name = asset.value("name").toString();
            if (name.endsWith(suffix)) ++matchingAssets;
            const QUrl url(asset.value("browser_download_url").toString());
            const QString digest = asset.value("digest").toString();
            const auto sizeValue = asset.value("size");
            const double size = sizeValue.toDouble(-1);
            const QString lowerDigest = digest.toLower();
            if (name.isEmpty() || QFileInfo(name).fileName() != name || name == "." || name == ".." || !name.endsWith(suffix) || sizeValue.isNull() || size <= 0 || size > 1024.0*1024*1024 || qFloor(size) != size ||
                !lowerDigest.startsWith("sha256:") || lowerDigest.size() != 71 ||
                !QRegularExpression("^sha256:[0-9a-f]{64}$").match(lowerDigest).hasMatch() ||
                asset.value("state").toString() != "uploaded" ||
                !UpdateGitHub::assetUrl(url, repository, tag, name)) continue;
            selected = asset;
        }
        if (matchingAssets == 1 && !selected.isEmpty()) {
            const QString name = selected.value("name").toString();
            const QString lowerDigest = selected.value("digest").toString().toLower();
            const qint64 size = selected.value("size").toInteger();
            if (sameReadyRelease && (m_updateReadyName != name || m_updateReadyDigest != lowerDigest || m_updateExpectedSize != qint64(size))) {
                m_updatePath.clear(); m_updateReadyVersion.clear(); m_updateReadyName.clear(); m_updateReadyDigest.clear();
                set("updateReady", false); sameReadyRelease = false;
            }
            m_updateAsset = selected; m_updateDigest = lowerDigest; m_updateExpectedSize = qint64(size); m_updateVersion = remote;
            set("updateTotal", size);
            set("updateAvailable", true);
            set("updateResult", sangeTr("Доступна версия ") + remote); set("updateError", ""); return;
        }
        if (matchingAssets) {
            set("updateReady", false);
            m_updateAsset = {};
            updateFailure("asset_invalid", sangeTr("Не удалось однозначно проверить файл обновления для этой системы."));
        } else {
            set("updateAvailable", false); set("updateReady", false);
            m_updateAsset = {}; m_updateDigest.clear(); m_updateVersion.clear(); m_updateExpectedSize = -1;
            set("updateError", ""); set("updateResult", sangeTr("Обновление для этой системы пока недоступно"));
        }
    });
}

void SoundCloud::downloadUpdate() {
    if (m_state.value("updateChecking").toBool() || !m_state.value("updateAvailable").toBool() || m_updateReply || m_state.value("updateDownloading").toBool() || m_state.value("updateInstalling").toBool() || m_updateAsset.isEmpty()) return;
    const QUrl url(m_updateAsset.value("browser_download_url").toString());
    const QString dir = QStandardPaths::writableLocation(
#ifdef Q_OS_ANDROID
        QStandardPaths::AppDataLocation
#else
        QStandardPaths::CacheLocation
#endif
    ) + "/updates";
    if (!QDir().mkpath(dir)) { set("updateError", sangeTr("Не удалось создать каталог для обновления.")); return; }
    const QStorageInfo storage(dir);
    if (storage.isValid() && storage.isReady() && storage.bytesAvailable() >= 0
        && storage.bytesAvailable() < m_updateExpectedSize) {
        set("updateErrorCode", "disk_space");
        Diagnostics::record(QStringLiteral("update.download code=disk_space"));
        set("updateError", sangeTr("Недостаточно свободного места для обновления."));
        return;
    }
    m_updatePath = dir + "/" + QFileInfo(m_updateAsset.value("name").toString()).fileName();
    m_updateFile = new QSaveFile(m_updatePath, this);
    if (!m_updateFile->open(QIODevice::WriteOnly)) { delete m_updateFile; m_updateFile = nullptr; set("updateError", sangeTr("Не удалось подготовить файл обновления.")); return; }
    m_updateHash = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);
    m_updateReceived = 0; set("updateDownloaded", 0); set("updateTotal", m_updateExpectedSize); set("updateReady", false); set("updateError", ""); set("updateErrorCode", ""); set("updateSpeed", 0); set("updateDownloading", true); set("updateResult", sangeTr("Скачивание обновления…"));
    QNetworkRequest req(url); req.setTransferTimeout(60000);
    // Скачиваем исходный пакет: размер и SHA-256 в релизе относятся к его байтам.
    req.setRawHeader("Accept-Encoding", "identity");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    m_updateReply = m_network->get(req);
    m_updateReply->setReadBufferSize(512 * 1024);
    connect(m_updateReply, &QNetworkReply::redirected, this, [this](const QUrl &target) {
        if (UpdateGitHub::downloadRedirect(target)) {
            emit m_updateReply->redirectAllowed();
            return;
        }
        set("updateErrorCode", "redirect_denied");
        Diagnostics::record(QStringLiteral("update.download code=redirect_denied"));
        set("updateError", sangeTr("Сервер перенаправил загрузку на запрещённый адрес."));
        cancelUpdateDownload();
    });
    connect(m_updateReply, &QNetworkReply::metaDataChanged, this, [this] {
        if (!m_updateReply) return;
        const QUrl finalUrl = m_updateReply->url();
        if (finalUrl != m_updateReply->request().url() && !UpdateGitHub::downloadRedirect(finalUrl)) {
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
                set("updateErrorCode", "download_length");
                Diagnostics::record(QStringLiteral("update.download code=download_length http=200"));
                set("updateError", sangeTr("Сервер указал некорректный размер обновления."));
                cancelUpdateDownload();
                return;
            }
        }
    });
    const auto receive = [this] {
        if (!m_updateReply || !m_updateFile) return;
        if (m_updateReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
            m_updateReply->readAll();
            return;
        }
        while (m_updateReply->bytesAvailable() > 0) {
            const QByteArray chunk = m_updateReply->read(256 * 1024);
            if (chunk.isEmpty()) break;
            if (chunk.size() > m_updateExpectedSize - m_updateReceived) {
                set("updateError", sangeTr("Файл превышает допустимый размер."));
                set("updateErrorCode", "download_size");
                return;
            }
            if (m_updateFile->write(chunk) != chunk.size()) {
                set("updateError", sangeTr("Не удалось записать файл обновления."));
                set("updateErrorCode", "download_write");
                return;
            }
            m_updateHash->addData(chunk);
            m_updateReceived += chunk.size();
        }
    };
    connect(m_updateReply, &QNetworkReply::readyRead, this, [this, receive] {
        receive();
        const auto code = m_state.value("updateErrorCode").toString();
        if (code.isEmpty()) return;
        Diagnostics::record(QStringLiteral("update.download code=%1 http=200").arg(code));
        cancelUpdateDownload();
    });
    disconnect(&m_updateProgressTimer, nullptr, this, nullptr);
    connect(&m_updateProgressTimer, &QTimer::timeout, this, [this, elapsed = QElapsedTimer{}, previous = qint64{0}]() mutable {
        const qint64 duration = elapsed.isValid() ? elapsed.restart() : 500;
        if (!elapsed.isValid()) elapsed.start();
        if (duration > 0) set("updateSpeed", (m_updateReceived - previous) * 1000 / duration);
        previous = m_updateReceived;
        set("updateDownloaded", m_updateReceived);
    });
    m_updateProgressTimer.start(500);
    connect(m_updateReply, &QNetworkReply::finished, this, [this, reply = m_updateReply, receive] {
        if (m_updateReply != reply) return;
        m_updateProgressTimer.stop();
        receive();
        const int status = reply ? reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() : 0;
        const bool ok = m_state.value("updateError").toString().isEmpty() && reply && reply->error() == QNetworkReply::NoError && status == 200 && m_updateExpectedSize > 0 && m_updateReceived == m_updateExpectedSize &&
            ("sha256:" + QString::fromLatin1(m_updateHash->result().toHex()) == m_updateDigest);
        m_updateHash.reset();
        m_updateReply = nullptr;
        set("updateDownloaded", m_updateReceived); set("updateTotal", m_updateExpectedSize);
        if (!ok) {
            QString code = m_state.value("updateErrorCode").toString();
            if (code.isEmpty()) {
                if (status != 200 || reply->error() != QNetworkReply::NoError) code = "download_http";
                else if (m_updateReceived != m_updateExpectedSize) code = "download_size";
                else code = "download_integrity";
                set("updateErrorCode", code);
            }
            Diagnostics::record(QStringLiteral("update.download code=%1 http=%2").arg(code).arg(status));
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
    set("updateDownloading", false); set("updateReady", false); set("updateResult", m_state.value("updateError").toString().isEmpty()
        ? sangeTr("Скачивание отменено") : sangeTr("Ошибка скачивания"));
}

void SoundCloud::installUpdate() {
    if (!m_state.value("updateReady").toBool() || m_state.value("updateInstalling").toBool() || m_updateReply || m_state.value("updateChecking").toBool() || m_updateReadyVersion != m_state.value("latestVersion").toString() || m_updateReadyVersion != m_updateVersion || m_updateReadyDigest != m_updateDigest || m_updateReadyName != m_updateAsset.value("name").toString()) return;
    set("updateInstalling", true);
    set("updateError", "");
    set("updateResult", sangeTr("Проверяем скачанный файл…"));
    const auto valid = std::make_shared<std::atomic_bool>(false);
    auto *worker = QThread::create([path = m_updatePath, size = m_updateExpectedSize,
                                   digest = m_updateDigest, valid] {
        QFile file(path);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        *valid = size > 0 && file.open(QIODevice::ReadOnly) && file.size() == size
            && hash.addData(&file) && file.error() == QFile::NoError && file.size() == size
            && "sha256:" + QString::fromLatin1(hash.result().toHex()) == digest;
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QThread::finished, this, [this, valid] {
        if (!valid->load()) {
            set("updateInstalling", false);
            set("updateReady", false);
            set("updateErrorCode", "install_integrity");
            Diagnostics::record(QStringLiteral("update.install code=install_integrity"));
            set("updateError", sangeTr("Проверенный файл обновления недоступен или повреждён."));
            set("updateResult", sangeTr("Ошибка проверки файла"));
            return;
        }
        startUpdateInstaller();
    }, Qt::QueuedConnection);
    worker->start();
}

void SoundCloud::startUpdateInstaller()
{
    savePlayback();
    QSettings settings;
    settings.setValue("updates/pendingVersion", m_updateVersion);
    settings.sync();
    set("updateResult", sangeTr("Передача системному установщику…"));
#ifdef Q_OS_ANDROID
    const jint result = QJniObject::callStaticMethod<jint>("org/scrip/app/ApkInstaller", "install", "(Landroid/content/Context;Ljava/lang/String;)I", QNativeInterface::QAndroidApplication::context().object(), QJniObject::fromString(m_updatePath).object());
    set("updateInstalling", false);
    if (result != 2) settings.remove("updates/pendingVersion");
    if (result == 3) { set("updateErrorCode", "apk_identity"); Diagnostics::record(QStringLiteral("update.install code=apk_identity")); set("updateError", sangeTr("APK не подходит для обновления установленной версии Sange.")); }
    else if (result == 1) { set("updateResult", sangeTr("Разрешите установку Sange в настройках Android, затем нажмите «Установить сейчас» ещё раз.")); set("updateError", sangeTr("Нужно разрешить установку приложений из этого источника.")); }
    else if (result == 2) { set("updateResult", sangeTr("Открыт системный установщик Android. Подтвердите или отмените установку там.")); set("updateError", ""); }
    else { set("updateResult", sangeTr("Не удалось открыть системный установщик Android.")); set("updateError", sangeTr("Android не открыл системный установщик APK.")); }
#elif defined(Q_OS_WIN)
    qint64 installerPid = 0;
    if (!QProcess::startDetached(m_updatePath, {}, QFileInfo(m_updatePath).absolutePath(), &installerPid)) {
        settings.remove("updates/pendingVersion");
        set("updateInstalling", false); set("updateError", sangeTr("Не удалось открыть мастер установки Windows.")); set("updateResult", sangeTr("Ошибка запуска установщика"));
    } else {
        set("updateError", "");
        set("updateResult", sangeTr("Мастер установки Windows открыт, Sange сейчас закроется. Завершите установку; результат будет проверен при следующем запуске."));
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
        // NSIS setup refuses to replace files of the running application, and
        // closing the window only hides Sange to the tray, so the setup would
        // wait forever. Exit fully; the pending version is verified at the
        // next start (see updates/pendingVersion handling in SoundCloud).
        QTimer::singleShot(0, this, [] { QCoreApplication::quit(); });
    }
#elif defined(Q_OS_MACOS)
    const bool opened = QDesktopServices::openUrl(QUrl::fromLocalFile(m_updatePath));
    set("updateInstalling", false);
    if (!opened) settings.remove("updates/pendingVersion");
    set("updateError", opened ? QString{} : sangeTr("Не удалось открыть образ обновления macOS."));
    set("updateResult", opened ? sangeTr("Образ открыт. Завершите Sange и перенесите новую версию в Applications, затем запустите её.")
                                : sangeTr("Ошибка открытия образа обновления"));
#elif defined(Q_OS_LINUX)
    const bool arch = m_updateReadyName.endsWith(".pkg.tar.zst");
    const QFileInfo packageInfo(m_updatePath);
    if (!packageInfo.isAbsolute() || packageInfo.fileName() != m_updateReadyName ||
        (!arch && !m_updateReadyName.endsWith(".deb"))) {
        settings.remove("updates/pendingVersion");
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


void SoundCloud::setAutomaticUpdateCheck(bool enabled)
{
    QSettings().setValue("updates/automaticCheck", enabled);
    set("automaticUpdateCheck", enabled);
    if (enabled) checkForUpdates(false);
}
