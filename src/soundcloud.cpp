#include "backendmessages.h"
#include "soundcloud.h"
#include "recommendations.h"
#include <QRegularExpression>
#include <utility>
#include <algorithm>
#include <cmath>
#include <memory>
#include <QSet>
#include <QBuffer>
#include <QPointer>
#include <QImage>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkReply>
#include <limits>
#include <QPointer>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QSettings>
#include "updategithub.h"
#include "diagnostics.h"
#include <QNetworkInformation>
#include <QGuiApplication>
#include <QClipboard>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QUrlQuery>
#include <QDebug>
#include <QScopeGuard>
#include <cstdio>
#ifdef Q_OS_LINUX
#include <mutex>
#include <thread>
#include <QThread>
#endif
#include <QMediaDevices>
#include <QAudioDevice>

#ifdef Q_OS_LINUX
struct SoundCloudStorageCompletion {
    std::mutex mutex;
    SoundCloud *owner = nullptr;
};
#endif
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
QString countryBlockMessage() { return sangeTr("SoundCloud недоступен из вашей страны. Попробуйте подключение через сервер Sange."); }
bool countryBlockedReply(QNetworkReply *reply) {
    return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 403
        && reply->peek(4096).contains("configured to block access from your country");
}
// Frequent checkpoints stay separate from multi-megabyte queue snapshots.
QString progressPath() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)).filePath("playback-progress.json");
}
QJsonObject readProgress() {
    QFile file(progressPath());
    if (!file.open(QIODevice::ReadOnly) || file.size() > 4096) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}
qint64 wavePosition(const QVariantMap &snapshot, const QString &mode) {
    const auto checkpoint = readProgress().value(mode).toObject().toVariantMap();
    const auto queue = snapshot.value("queue").toList();
    const int index = snapshot.value("index", -1).toInt();
    if (index >= 0 && index < queue.size()
        && checkpoint.value("account") == snapshot.value("account")
        && checkpoint.value("track") == queue[index].toMap().value("urn"))
        return qMax<qint64>(0, checkpoint.value("position").toLongLong());
    return qMax<qint64>(0, snapshot.value("position").toLongLong());
}
QByteArray callbackPage(bool valid, bool receivedCode, const QString &retryToken) {
    static const QByteArray page = [] {
        QFile file(":/resources/callback.html");
        if (!file.open(QIODevice::ReadOnly)) return QByteArray{};
        auto html = file.readAll();
        QImage logo(":/qt/qml/SCrip/assets/blob.png");
        QBuffer buffer;
        buffer.open(QIODevice::WriteOnly);
        if (!logo.isNull())
            logo.scaledToWidth(160, Qt::SmoothTransformation).save(&buffer, "PNG");
        html.replace("LOGO_DATA", buffer.data().toBase64());
        return html;
    }();
    auto html = page;
    html.replace("PAGE_LANGUAGE", QCoreApplication::translate("Backend", "ru").toUtf8());
    html.replace("RETRY_ACTION", retryToken.isEmpty() ? QByteArray{} :
        ("<p class=retry><a href='/retry?token=" + retryToken.toUtf8() + sangeTr("'>Повторить вход</a></p>").toUtf8()));
    if (!valid)
        return html.replace("PAGE_TITLE", sangeTr("Начните вход в Sange").toUtf8()).replace("PAGE_MESSAGE", sangeTr("Откройте приложение и нажмите «Войти в SoundCloud».").toUtf8());
    if (!receivedCode)
        return html.replace("PAGE_TITLE", sangeTr("Вход не завершён").toUtf8()).replace("PAGE_MESSAGE", sangeTr("Нажмите «Повторить вход», чтобы начать заново в этой вкладке.").toUtf8());
    return html.replace("PAGE_TITLE", sangeTr("Вернитесь в Sange").toUtf8()).replace("PAGE_MESSAGE", sangeTr("Аккаунт SoundCloud подключён. Эту вкладку можно закрыть.").toUtf8());
}
QString nonce() {
    QByteArray bytes(32, Qt::Uninitialized);
    for (auto &c : bytes) c = char(QRandomGenerator::system()->generate() & 255);
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}
QVariantList items(const QJsonDocument &doc) {
    QJsonArray array = doc.isArray() ? doc.array() : doc.object().value("collection").toArray();
    QVariantList result;
    for (const auto &value : array) {
        auto item = value.toObject();
        if (item.contains("origin")) item = item.value("origin").toObject();
        if (item.contains("track")) item = item.value("track").toObject();
        if (item.contains("playlist")) item = item.value("playlist").toObject();
        if (!item.isEmpty()) result.append(item.toVariantMap());
    }
    return result;
}
QString apiPath(const QString &kind, const QString &urn) {
    return "/" + kind + "/" + QString::fromLatin1(QUrl::toPercentEncoding(urn));
}
}

void TrackModel::update(const QVariantList &items) {
    if (items.isEmpty() && !m_items.isEmpty()) {
        beginResetModel(); m_items.clear(); endResetModel(); return;
    }
    // Rows are presentation slots: changing collections must not destroy every
    // visible delegate (including its artwork and input handlers). Selection is
    // tracked separately by the collection context in QML.
    const int common = qMin(m_items.size(), items.size());
    for (int i = 0; i < common; ++i) {
        if (m_items[i] != items[i]) { m_items[i] = items[i]; emit dataChanged(index(i), index(i)); }
    }
    if (items.size() < m_items.size()) {
        beginRemoveRows({}, items.size(), m_items.size() - 1);
        while (m_items.size() > items.size()) m_items.removeLast();
        endRemoveRows();
    } else if (items.size() > m_items.size()) {
        beginInsertRows({}, m_items.size(), items.size() - 1);
        for (int i = common; i < items.size(); ++i) m_items.append(items[i]);
        endInsertRows();
    }
}

void TrackModel::append(const QVariantList &items) {
    if (items.isEmpty()) return;
    beginInsertRows({}, m_items.size(), m_items.size() + items.size() - 1);
    m_items.append(items); endInsertRows();
}

bool TrackModel::moveItem(int from, int to) {
    if (from < 0 || to < 0 || from >= m_items.size() || to >= m_items.size() || from == to) return false;
    if (!beginMoveRows({}, from, from, {}, to > from ? to + 1 : to)) return false;
    m_items.move(from, to); endMoveRows(); return true;
}
bool TrackModel::removeItem(int index) {
    if (index < 0 || index >= m_items.size()) return false;
    beginRemoveRows({}, index, index); m_items.removeAt(index); endRemoveRows(); return true;
}

SoundCloud::SoundCloud(QObject *parent, QNetworkAccessManager *network, std::shared_ptr<SecretStore> secrets) : QObject(parent),
    m_systemStore(!secrets),
    m_authStorage(secrets ? std::move(secrets) : systemSecretStore()),
    m_network(network ? network : new QNetworkAccessManager(this)) {
    connect(m_network, &QNetworkAccessManager::finished, this, [this](QNetworkReply *reply) {
        const auto host = reply->url().host();
        if (host != "api.soundcloud.com" && host != "secure.soundcloud.com"
            && host != "scrip-auth.scrip-desktop-aca3d9.workers.dev") return;
        if (countryBlockedReply(reply)) {
            set("connectionCountryBlocked", true); set("connectionIssue", true);
            return;
        }
        const auto error = reply->error();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status >= 200 && status < 300) {
            set("connectionIssue", false);
            if (host == "api.soundcloud.com" || reply->url().path().startsWith("/api/")) set("connectionCountryBlocked", false);
        }
        else if (status == 403 || (!status && (error == QNetworkReply::HostNotFoundError || error == QNetworkReply::TimeoutError
            || error == QNetworkReply::ConnectionRefusedError || error == QNetworkReply::RemoteHostClosedError
            || error == QNetworkReply::ProxyConnectionRefusedError || error == QNetworkReply::ProxyTimeoutError)))
            set("connectionIssue", true);
    });
    auto dir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/SCrip";
    QDir().mkpath(dir);
    m_configPath = dir + "/soundcloud.json";
    m_sessionPath = dir + "/session.json";
    m_state = {{"relayEnabled", QSettings().value("network/apiRelay", false).toBool()}, {"configured", false}, {"connected", false}, {"signedIn", false}, {"busy", false},
        {"home", QVariantList{}}, {"homeBusy", false}, {"homeError", ""}, {"authBusy", false}, {"error", ""}, {"status", sangeTr("Подключите SoundCloud")}, {"tracks", QVariantList{}},
        {"queue", QVariantList{}}, {"profile", QVariantMap{}}, {"current", QVariantMap{}}, {"restoreCleared", false},
        {"playing", false}, {"playbackActive", false}, {"position", 0}, {"duration", 0}, {"hasMore", false},
        {"heading", sangeTr("Откройте свою музыку")}, {"configPath", m_configPath}, {"repeat", false}, {"repeatMode", 0}, {"shuffle", false}, {"crossfade", false}, {"waveMode", ""}, {"waveBusy", false}, {"waveError", ""},
        {"updateChecking", false}, {"updateAvailable", false}, {"updateError", ""}, {"updateResult", ""}, {"updateManual", false}};
#ifdef Q_OS_LINUX
    m_storageRetryTimer.setSingleShot(true);
    m_storageRetryTimer.setInterval(2000);
    connect(&m_storageRetryTimer, &QTimer::timeout, this, [this] { loadStorage(true); });
    if (m_systemStore) {
        loadStorage(!network);
    } else {
        QJsonObject connection, session;
        m_storageReady = m_authStorage.load("connection", m_configPath, connection)
            && m_authStorage.load("session", m_sessionPath, session);
        if (m_storageReady) {
            m_connection = connection; loadConfig();
            if (session.value("client_id").toString() == m_clientId && (!m_useWorker || session.value("user_session").toBool())) {
                m_access = session.value("access_token").toString(); m_refresh = session.value("refresh_token").toString();
                m_expires = session.value("expires_at").toVariant().toLongLong(); m_userSession = session.value("user_session").toBool();
            }
        } else fail(AuthStorage::errorMessage());
    }
#else
    QJsonObject connection, session;
    m_storageReady = m_authStorage.load("connection", m_configPath, connection)
        && m_authStorage.load("session", m_sessionPath, session);
    if (m_storageReady) {
        m_connection = connection;
        loadConfig();
        if (session.value("client_id").toString() == m_clientId && (!m_useWorker || session.value("user_session").toBool())) {
            m_access = session.value("access_token").toString(); m_refresh = session.value("refresh_token").toString();
            m_expires = session.value("expires_at").toVariant().toLongLong(); m_userSession = session.value("user_session").toBool();
        }
    } else fail(AuthStorage::errorMessage());
#endif
    m_volumeSaveTimer.setSingleShot(true); m_volumeSaveTimer.setInterval(250);
    connect(&m_volumeSaveTimer, &QTimer::timeout, this, [this] { QSettings().setValue("player/volume", volumeLevel()); });
    if (auto *gui = qobject_cast<QGuiApplication *>(qApp))
        connect(gui, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) savePlaybackPosition();
#ifdef Q_OS_LINUX
            else if (m_systemStore && !m_userSession && !m_state.value("authBusy").toBool()
                     && !m_storageRetryTimer.isActive()) {
                // The desktop keyring can become available after the bounded
                // startup retries. Recheck it when the user returns to Sange.
                m_storageLoadFailures = 0;
                loadStorage(true);
            }
#endif
        });
    m_saveTimer.setInterval(15000);
    connect(&m_saveTimer, &QTimer::timeout, this, &SoundCloud::savePlaybackPosition);
    m_player.setAudioOutput(&m_audio);
    m_sparePlayer.setAudioOutput(&m_preloadAudio);
    m_preloadAudio.setVolume(0);
    auto *devices = new QMediaDevices(this);
    QSettings preferences;
#ifndef Q_OS_ANDROID
    m_audioDeviceId = preferences.value("player/audioDevice").toString();
#endif
    connect(devices, &QMediaDevices::audioOutputsChanged, this, &SoundCloud::updateAudioDevice);
    updateAudioDevice();
    m_sleepTimer.setTimerType(Qt::PreciseTimer);
    m_sleepTimer.setInterval(100);
    connect(&m_sleepTimer, &QTimer::timeout, this, &SoundCloud::updateSleepTimer);
    set("sleepRemaining", -1);
    set("sleepAtEnd", false);
    clearLoop();
    set("playbackQuality", qBound(0, preferences.value("player/playbackQuality", 0).toInt(), 1));
    set("hidePreviewTracks", preferences.value("player/hidePreviewTracks", false).toBool());
    set("preloadEnabled", preferences.value("player/preloadEnabled", true).toBool());
    set("preloadWifiOnly", preferences.value("player/preloadWifiOnly", false).toBool());
    set("wifiPolicyAvailable", false);
#ifdef Q_OS_ANDROID
    QNetworkInformation::loadBackendByFeatures(QNetworkInformation::Feature::TransportMedium);
    if (auto *info = QNetworkInformation::instance(); info && info->supports(QNetworkInformation::Feature::TransportMedium)) {
        set("wifiPolicyAvailable", true);
        connect(info, &QNetworkInformation::transportMediumChanged, this, [this] { updatePreloadPolicy(); });
    }
#endif
    m_streamCache.setBackgroundEnabled(preloadAllowed());
    const int repeatMode = qBound(0, preferences.value("player/repeatMode",
        preferences.value("player/repeat", false).toBool() ? 1 : 0).toInt(), 2);
    set("repeatMode", repeatMode); set("repeat", repeatMode == 1);
    preferences.setValue("player/repeatMode", repeatMode);
    set("shuffle", preferences.value("player/shuffle", false).toBool());
    m_audio.setVolume(preferences.value("player/volume", 0.7).toDouble());
    set("volume", m_audio.volume());
    for (int i = 0; i < AudioDsp::bandCount; ++i)
        m_equalizerGains[i] = qBound(-12.0, preferences.value(QString("player/equalizer/%1").arg(i), 0).toDouble(), 12.0);
    m_equalizerPreview.configure(48000, 0, m_equalizerGains);
    m_playerEffects.setGains(m_equalizerGains); m_spareEffects.setGains(m_equalizerGains);
    set("equalizerPresets", preferences.value("player/equalizerPresets").toList());
    m_equalizerEnabled = equalizerAvailable() && preferences.value("player/equalizerEnabled", false).toBool();
    m_spectrum = m_spectrumTarget = QVariantList(AudioDsp::spectrumBands, 0.0);
    updateAudioRouting();
#ifdef Q_OS_ANDROID
    // На мобильных устройствах переходы между треками отключены, включая старую настройку.
    set("crossfade", false);
    // Диагностический A/B-переключатель; обычный режим сохраняет предзагрузку.
    m_androidPreload = !qEnvironmentVariableIsSet("SCRIP_ANDROID_PRELOAD") ||
        qEnvironmentVariableIntValue("SCRIP_ANDROID_PRELOAD") == 1;
#else
    m_crossfadeSeconds = qBound(0, preferences.value("player/crossfadeSeconds",
        preferences.value("player/crossfade", false).toBool() ? 3 : 0).toInt(), 12);
    set("crossfade", m_crossfadeSeconds > 0);
#endif
    set("crossfadeSeconds", m_crossfadeSeconds);
    m_volumeFade.setDuration(65);
    connect(&m_volumeFade, &QVariantAnimation::valueChanged, this, [this](const QVariant &level) {
        updateOutputVolume(level.toDouble());
    });
    m_crossfade.setEasingCurve(QEasingCurve::InOutSine);
    connect(&m_crossfade, &QVariantAnimation::valueChanged, this, [this] {
        updateOutputVolume(volumeLevel());
    });
    connect(&m_crossfade, &QVariantAnimation::finished, this, [this] { finishCrossfade(); });
    m_waveRetryTimer.setSingleShot(true);
    connect(&m_waveRetryTimer, &QTimer::timeout, this, [this] {
        set("waveBusy", false);
        refillWave();
    });
    m_waveAudioTimer.setInterval(33);
    connect(&m_waveAudioTimer, &QTimer::timeout, this, [this] {
        auto envelope = [](double current, double target) {
            const double value = current + (target - current) * (target > current ? 0.65 : 0.18);
            return value < 0.001 ? 0.0 : value;
        };
        const auto level = m_waveLevel, bass = m_waveBass, beat = m_waveBeat;
        m_waveLevel = envelope(m_waveLevel, m_waveTargetLevel);
        m_waveBass = envelope(m_waveBass, m_waveTargetBass);
        m_waveBeat = qMax(m_waveTargetBeat, m_waveBeat * 0.80);
        if (m_waveBeat < 0.001) m_waveBeat = 0;
        m_waveTargetLevel *= 0.85; m_waveTargetBass *= 0.85; m_waveTargetBeat = 0;
        const auto spectrum = m_spectrum;
        for (int i = 0; i < m_spectrum.size(); ++i) {
            const double current = m_spectrum[i].toDouble(), target = m_spectrumTarget[i].toDouble();
            // Gentle spectrum attack/release, independent from the beat animation.
            const double value = current + (target - current) * (target > current ? 0.24 : 0.085);
            m_spectrum[i] = value < 0.001 ? 0.0 : value;
            m_spectrumTarget[i] = target * 0.95;
        }
        if (m_spectrum != spectrum) emit spectrumChanged();
        if (m_waveLevel != level || m_waveBass != bass || m_waveBeat != beat) emit waveAudioChanged();
    });
    for (auto *effects : {&m_playerEffects, &m_spareEffects}) {
        connect(effects, &AudioEffects::failed, this, [this](const QString &error) {
            if (!m_equalizerEnabled) return;
            setEqualizerEnabled(false); m_equalizerError = error; emit soundControlsChanged();
        });
        connect(effects, &AudioEffects::spectrumReady, this, [this, effects](const QVariantList &bins) {
            if (m_trackVisualActive && effects == (m_activePlayer == &m_player ? &m_playerEffects : &m_spareEffects)) m_spectrumTarget = bins;
        });
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    connect(&m_waveOutput, &QAudioBufferOutput::audioBufferReceived, &m_playerEffects,
            [this](const QAudioBuffer &buffer) { m_playerEffects.enqueue(buffer); }, Qt::DirectConnection);
    connect(&m_waveSpareOutput, &QAudioBufferOutput::audioBufferReceived, &m_spareEffects,
            [this](const QAudioBuffer &buffer) { m_spareEffects.enqueue(buffer); }, Qt::DirectConnection);
#endif
    QList<QMediaPlayer *> players{&m_player, &m_sparePlayer};
    for (auto *media : players) {
        connect(media, &QMediaPlayer::sourceChanged, this, [this, media] {
            (media == &m_player ? m_playerEffects : m_spareEffects).clear();
        });
        connect(media, &QMediaPlayer::playbackStateChanged, this, [this, media](QMediaPlayer::PlaybackState state) {
            if (state != QMediaPlayer::PlayingState)
                (media == &m_player ? m_playerEffects : m_spareEffects).clear();
            updateAudioRouting();
        });
        connect(media, &QMediaPlayer::sourceChanged, this, [this, media] {
            if (media == m_activePlayer && m_controlsTrack.isEmpty()) updateAudioRouting();
        });
        connect(media, &QMediaPlayer::positionChanged, this, [this, media](qint64 p) {
            if (media != m_activePlayer || m_playbackRecovering) return;
            // Restore/seek emits positionChanged too; count progress only after the
            // saved start position has actually advanced while Qt is playing.
            if (p > m_startupInitialPosition && m_startupAudible) {
                startupStage("first_progress"); m_startupAudible = false; m_startupPending = false;
            }
            if (!m_restoringPlayback && m_pendingSeek < 0) {
                set("position", p);
                if (!m_state.value("playbackActive").toBool()) savePlaybackPosition();
            }
            if (m_applyingSeek || m_restoringPlayback || m_pendingSeek >= 0 ||
                !m_state.value("playbackActive").toBool() ||
                media->playbackState() != QMediaPlayer::PlayingState) return;
            if (loopAt(p)) return;
            const qint64 duration = media->duration();
            const qint64 remaining = duration - p;
            if (m_sleepAtEnd && m_sleepFade && duration > 0) {
                m_sleepGain = qBound(0.0, remaining / 10000.0, 1.0);
                updateOutputVolume(volumeLevel());
            }
            const int window = int(qMin<qint64>(m_crossfadeSeconds * 1000, duration / 2));
            if (remaining > 0 && remaining <= window && !m_crossfadeStarted)
                beginCrossfade(int(remaining));
        });
        connect(media, &QMediaPlayer::seekableChanged, this, [this, media](bool) {
            if (media == m_activePlayer) { applyPendingSeek(); emit catalogChanged(); }
        });
        connect(media, &QMediaPlayer::durationChanged, this, [this, media](qint64 d) { if (media == m_activePlayer && !m_playbackRecovering) set("duration", d); });
        connect(media, &QMediaPlayer::playbackStateChanged, this, [this, media] {
            if (media != m_activePlayer) { holdPreloadedAudio(media); return; }
            const bool playing = media->playbackState() == QMediaPlayer::PlayingState;
            set("playing", playing);
            if (playing) m_streamCache.warm(media->source());
            else m_streamCache.suspend();
            if (playing) {
                set("buffering", false);
                if (m_startupPending && !m_startupAudible) { startupStage("qt_playing"); m_startupAudible = true; }
            }
        });
        connect(media, &QMediaPlayer::errorOccurred, this, [this, media](QMediaPlayer::Error e, const QString &) {
            if (media == m_activePlayer && e != QMediaPlayer::NoError) {
                qWarning() << "SangePlayback backend_error" << int(e) << "status" << int(media->mediaStatus())
                    << "position_ms" << media->position() << "duration_ms" << media->duration();
                if (m_startupPending && m_startupUsedPreload && !m_preloadedRetryUsed) {
                    m_preloadedRetryUsed = true;
                    startupStage("preloaded_url_refresh");
                    startTrack(m_state.value("current").toMap(), m_state.value("playbackActive").toBool(),
                               media->position(), true);
                    return;
                }
                if (m_startupPending && m_streamCandidateIndex + 1 < m_streamCandidates.size()) {
                    startupStage("qt_error_fallback");
                    nextStream(m_playGeneration, "qt_error");
                    return;
                }
                recoverPlayback();
            }
        });
        connect(media, &QMediaPlayer::mediaStatusChanged, this, [this, media](QMediaPlayer::MediaStatus status) {
            if (media != m_activePlayer) {
                holdPreloadedAudio(media);
                return;
            }
            if (m_playbackRecovering) return;
            if (m_startupPending && !m_startupLoadedLogged && m_startupSourceSet && !media->source().isEmpty() &&
                (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia)) {
                startupStage("qt_loaded"); m_startupLoadedLogged = true;
            }
            // BufferingMedia уже содержит достаточно данных для продолжения; StalledMedia — нет.
            set("buffering", status == QMediaPlayer::LoadingMedia || status == QMediaPlayer::StalledMedia ||
                (status == QMediaPlayer::BufferingMedia && media->playbackState() != QMediaPlayer::PlayingState));
            applyPendingSeek();
            if (m_restoringPlayback && m_pendingSeek < 0 && (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia)) {
                if (m_restorePosition > 0) player().setPosition(player().duration() > 0 ? qMin(m_restorePosition, player().duration()) : m_restorePosition);
                m_restoringPlayback = false;
                set("position", player().position());
                if (m_state.value("playbackActive").toBool()) player().play();
            }
            if (status == QMediaPlayer::EndOfMedia && !m_playbackRecovering && m_state.value("playbackActive").toBool()) {
                const qint64 expected = m_state.value("current").toMap().value("duration").toLongLong();
                if (expected > 0 && media->position() + 5000 < expected) recoverPlayback();
                else if (m_sleepAtEnd) finishSleepTimer();
                else if (!loopAt(media->position())) advancePlayback(true);
            }
        });
    }
    m_playbackRecoveryTimer.setSingleShot(true);
    connect(&m_playbackRecoveryTimer, &QTimer::timeout, this, &SoundCloud::checkPlaybackConnection);
    m_playbackWatchdog.setInterval(1000);
    connect(&m_playbackWatchdog, &QTimer::timeout, this, [this] {
        if (!m_state.value("playbackActive").toBool() || m_playbackRecovering ||
            m_state.value("current").toMap().isEmpty()) { m_playbackIdleSeconds = 0; return; }
        const auto position = player().position();
        if (position != m_watchdogPosition && m_state.value("playing").toBool()) {
            m_watchdogPosition = position; m_playbackIdleSeconds = 0;
            if (position > m_startupInitialPosition + 15000) {
                m_playbackRetries = 0; m_failedPlaybackTracks.clear();
            }
        } else if (++m_playbackIdleSeconds >= 10) {
            // Qt may stay Playing/Loading forever without reporting an error.
            qWarning() << "SangePlayback stalled status" << int(player().mediaStatus())
                << "position_ms" << position << "duration_ms" << player().duration()
                << "retry" << m_playbackRetries << "candidate" << m_streamCandidateIndex;
            m_playbackIdleSeconds = 0;
            if (m_startupPending && m_streamCandidateIndex + 1 < m_streamCandidates.size()) {
                m_restorePosition = m_startupInitialPosition;
                m_restoringPlayback = m_restorePosition > 0;
                m_streamCache.interrupt(player().source());
                player().stop(); player().setSource(QUrl{});
                // Invalidate a resolver that may still complete for the old candidate.
                nextStream(++m_playGeneration, "stall_fallback");
            } else recoverPlayback();
        }
    });
    m_playbackWatchdog.start();
    connect(this, &SoundCloud::signedInChanged, this, &SoundCloud::tryRestoreAndroidTrack);
    connect(&m_callback, &QTcpServer::newConnection, this, &SoundCloud::callbackConnection);
    m_loginTimeout.setSingleShot(true); m_loginTimeout.setInterval(600000);
    connect(&m_loginTimeout, &QTimer::timeout, this, [this] { cancelLogin(); fail(sangeTr("Время ожидания входа истекло. Попробуйте снова.")); });
    if (!network) {
        QSettings settings;
        set("automaticUpdateCheck", settings.value("updates/automaticCheck", true).toBool());
        set("updateLastCheck", settings.value("updates/lastCheck").toString());
        const auto pending = UpdateGitHub::stableVersion(settings.value("updates/pendingVersion").toString());
        if (!pending.isNull()) {
            const auto current = UpdateGitHub::stableVersion(QCoreApplication::applicationVersion());
            const bool installed = QVersionNumber::compare(current, pending) >= 0;
            set("updateInstallResult", installed ? sangeTr("Обновление установлено.")
                                                : sangeTr("Предыдущее обновление не установилось."));
            Diagnostics::record(installed ? QStringLiteral("update.install code=version_confirmed")
                                          : QStringLiteral("update.install code=version_unchanged"));
        }
        settings.remove("updates/pendingVersion");
        connect(&m_updateCheckTimer, &QTimer::timeout, this, [this] { checkForUpdates(false); });
        m_updateCheckTimer.start(6 * 60 * 60 * 1000);
    }
    QTimer::singleShot(0, this, [this, network] {
        if (!network) checkForUpdates(false);
#if !defined(Q_OS_LINUX)
        if (m_state.value("configured").toBool() && (!m_useWorker || m_userSession)) connectCatalog();
#else
        if (!m_systemStore && m_state.value("configured").toBool() && (!m_useWorker || m_userSession)) connectCatalog();
#endif
    });
}
SoundCloud::~SoundCloud() {
    if (m_volumeSaveTimer.isActive()) {
        m_volumeSaveTimer.stop(); QSettings().setValue("player/volume", volumeLevel());
    }
    savePlayback();
    m_progressStore.flush();
#ifdef Q_OS_LINUX
    if (m_storageCompletion) {
        std::lock_guard lock(m_storageCompletion->mutex);
        m_storageCompletion->owner = nullptr;
    }
#endif
}
#ifdef Q_OS_LINUX
void SoundCloud::loadStorage(bool autoConnect) {
    if (m_storageLoading) return;
    m_storageLoading = true;
    if (!m_storageCompletion) {
        m_storageCompletion = std::make_shared<SoundCloudStorageCompletion>();
        m_storageCompletion->owner = this;
    }
    auto storage = m_authStorage;
    const auto configPath = m_configPath, sessionPath = m_sessionPath;
    const int epoch = m_epoch;
    auto completion = m_storageCompletion;
    std::thread([storage, configPath, sessionPath, completion, autoConnect, epoch]() mutable {
        QJsonObject connection, session;
        const bool ok = storage.load("connection", configPath, connection)
            && storage.load("session", sessionPath, session);
        std::lock_guard lock(completion->mutex);
        if (auto *owner = completion->owner) {
            QMetaObject::invokeMethod(owner, [owner, ok, connection, session, autoConnect, epoch] {
                owner->m_storageLoading = false;
                if (epoch == owner->m_epoch)
                    owner->finishStorageLoad(ok, connection, session, autoConnect);
            }, Qt::QueuedConnection);
        }
    }).detach();
}
void SoundCloud::finishStorageLoad(bool ok, const QJsonObject &connection, const QJsonObject &session, bool autoConnect) {
    Q_ASSERT(QThread::currentThread() == thread());
    m_storageReady = ok;
    if (ok) {
        m_storageRetryTimer.stop();
        clearError();
        m_connection = connection;
        loadConfig();
        if (session.value("client_id").toString() == m_clientId && (!m_useWorker || session.value("user_session").toBool())) {
            m_access = session.value("access_token").toString(); m_refresh = session.value("refresh_token").toString();
            m_expires = session.value("expires_at").toVariant().toLongLong(); m_userSession = session.value("user_session").toBool();
        }
    } else {
        fail(AuthStorage::errorMessage());
    }
    // Secret Service can temporarily report no items while its collections are
    // starting. An error-free empty read must not permanently strand a saved
    // account on the welcome screen. These bounded retries only read storage.
    if (!ok || (m_useWorker && !m_userSession)) {
        if (++m_storageLoadFailures < 15) m_storageRetryTimer.start();
    } else m_storageLoadFailures = 0;
    if (ok && autoConnect && m_state.value("configured").toBool() && (!m_useWorker || m_userSession)) connectCatalog();
}
#endif
bool SoundCloud::previewHidden(const QVariantMap &track) const {
    return m_state.value("hidePreviewTracks").toBool()
        && (track.value("access").toString() == "preview" || m_previewOnlyTracks.contains(urn(track)));
}
QVariantList SoundCloud::visibleTracks(const QVariantList &tracks) const {
    if (!m_state.value("hidePreviewTracks").toBool()) return tracks;
    QVariantList result;
    for (const auto &track : tracks) if (!previewHidden(track.toMap())) result.append(track);
    return result;
}
QVariantList SoundCloud::collectionTracks() const {
    const auto tracks = m_state.value("tracks").toList();
    // Global track search is the only surface that retains preview results.
    return m_lastPath.startsWith("/tracks?") ? tracks : visibleTracks(tracks);
}
QVariantList SoundCloud::homeShelves() const {
    auto shelves = m_state.value("home").toList();
    if (!m_state.value("hidePreviewTracks").toBool()) return shelves;
    QVariantList result;
    for (const auto &entry : shelves) {
        auto shelf = entry.toMap();
        const auto tracks = visibleTracks(shelf.value("tracks").toList());
        if (tracks.isEmpty()) continue;
        shelf["tracks"] = tracks; result.append(shelf);
    }
    return result;
}
QVariantMap SoundCloud::state() const {
    if (!m_state.value("hidePreviewTracks").toBool()) return m_state;
    auto result = m_state;
    result["tracks"] = collectionTracks();
    result["playlistTracks"] = playlistRows();
    result["home"] = homeShelves();
    return result;
}
void SoundCloud::prunePreviewQueue() {
    if (!m_state.value("hidePreviewTracks").toBool()) return;
    syncQueueOrder();
    int index = m_queueIndex;
    bool changed = false;
    for (int i = m_queue.size() - 1; i >= 0; --i) {
        if (!previewHidden(m_queue[i].toMap())) continue;
        if (i < m_queueIndex) --index;
        m_queue.removeAt(i); m_queueIds.removeAt(i); changed = true;
    }
    if (!changed) return;
    m_queueIndex = index < m_queue.size() ? index : -1;
    m_plannedId = -1; m_forceNext = false;
    syncQueueOrder(); cancelPreload();
    set("queue", m_queue); set("queueIndex", m_queueIndex);
}
void SoundCloud::setHidePreviewTracks(bool enabled) {
    if (m_state.value("hidePreviewTracks").toBool() == enabled) return;
    QSettings().setValue("player/hidePreviewTracks", enabled);
    set("hidePreviewTracks", enabled);
    m_trackModel.update(collectionTracks());
    emit collectionTracksChanged(); emit playlistRowsChanged(); emit homeShelvesChanged();
    if (enabled) {
        const auto current = m_state.value("current").toMap();
        if (previewHidden(current)) startTrack(current, m_state.value("playbackActive").toBool());
        else prunePreviewQueue();
        savePlayback(); prepareNext();
        if (collectionTracks().isEmpty() && !m_nextHref.isEmpty()) more();
        if (playlistRows().isEmpty() && !m_playlistNext.isEmpty()) loadPlaylist(m_searchPlaylistItem, true);
    }
}
void SoundCloud::set(const QString &key, const QVariant &input) {
    static const bool measure = qEnvironmentVariableIntValue("SCRIP_PERF") == 1;
    QElapsedTimer elapsed;
    if (measure) elapsed.start();
    const auto report = qScopeGuard([&] {
        if (measure && elapsed.elapsed() >= 10) {
            std::fprintf(stderr, "SCripPerf state=%s elapsed_ms=%lld\n", key.toUtf8().constData(),
                         static_cast<long long>(elapsed.elapsed()));
            std::fflush(stderr);
        }
    });
    QVariant value = input;
    if ((key == "likePending" || key == "engagementPending") && input != m_state.value(key))
        ++m_engagementRevision;
    if ((key == "signedIn" && !value.toBool()) ||
        (key == "profile" && urn(value.toMap()) != urn(m_state.value("profile").toMap()))) {
        ++m_likeGeneration; ++m_likeRevision; set("likePending", QVariantMap{});
        m_likedTracks.clear(); m_likeOverrides.clear(); m_likePages.clear(); m_firstLikes = {}; m_likesComplete = false;
    }
    if ((key == "signedIn" && !value.toBool()) ||
        (key == "profile" && urn(value.toMap()) != urn(m_state.value("profile").toMap()))) {
        if (key == "signedIn" || !urn(m_state.value("profile").toMap()).isEmpty()) {
            ++m_listing; ++m_profileBrowseGeneration; m_listings.clear(); m_nextHref.clear();
        }
        cancelCollectionSearch(); m_commentTrack.clear();
        m_undoQueue.clear(); set("queueUndoAvailable", false);
        m_moments.clear();
        set("moments", QVariantList{});
        resetSocialState();
        m_followPages.clear();
        set("followings", QVariantMap{}); set("followingPending", QVariantMap{});
        set("followingsReady", false); set("followingsLoading", false);
        ++m_commentsGeneration; m_commentsNext.clear(); m_commentsPages.clear(); m_comments.clear(); emit commentsChanged();
        m_likedTracks.clear(); m_likeOverrides.clear(); m_likePages.clear(); m_firstLikes = {}; m_likesComplete = false;
    }
    if ((key == "profile" && urn(value.toMap()) != m_recommendationAccount) ||
        (key == "signedIn" && !value.toBool())) {
        ++m_homeGeneration; ++m_waveGeneration; set("waveBusy", false); set("homeBusy", false);
        loadRecommendationPreferences(key == "profile" ? urn(value.toMap()) : QString{});
    }
    if (key == "current") value = withLikeState(value.toMap());
    else if (key == "tracks" && m_collectionAppendOffset >= 0) {
        auto rows = value.toList();
        for (int i = m_collectionAppendOffset; i < rows.size(); ++i) rows[i] = withLikeState(rows[i].toMap());
        value = rows;
    } else if (key == "tracks" || key == "queue" || key == "playlistTracks") value = withLikeStates(value.toList());
    else if (key == "home") {
        auto shelves = value.toList();
        for (auto &entry : shelves) {
            auto shelf = entry.toMap(); shelf["tracks"] = withLikeStates(shelf.value("tracks").toList()); entry = shelf;
        }
        value = shelves;
    }
    // Refresh selected/queued credits without replacing the uploader or restarting
    // playback. Legacy and partial objects without the field remain compatible.
    if (key == "tracks" || key == "playlistTracks") {
        QHash<QString, QVariant> credits;
        const auto creditRows = value.toList();
        for (int i = key == "tracks" && m_collectionAppendOffset >= 0 ? m_collectionAppendOffset : 0; i < creditRows.size(); ++i) {
            const auto track = creditRows[i].toMap();
            if (track.contains("metadata_artist") && !urn(track).isEmpty())
                credits.insert(urn(track), track.value("metadata_artist"));
        }
        auto updateCredit = [&credits](QVariantMap &track) {
            const auto credit = credits.constFind(urn(track));
            if (credit == credits.cend() || track.value("metadata_artist") == *credit) return false;
            track["metadata_artist"] = *credit; return true;
        };
        auto current = m_state.value("current").toMap();
        if (updateCredit(current)) set("current", current);
        auto queue = m_queue; bool queueChanged = false;
        for (auto &entry : queue) {
            auto track = entry.toMap();
            if (updateCredit(track)) { entry = track; queueChanged = true; }
        }
        if (queueChanged) { set("queue", queue); savePlayback(); }
    }
    if (key == "queue") m_queue = value.toList();
    if (m_state.value(key) == value && (key != "tracks" || !m_state.value("hidePreviewTracks").toBool())) return;
    m_state[key] = value;
    if (key == "playbackActive") {
        if (value.toBool()) m_saveTimer.start();
        else { m_saveTimer.stop(); savePlaybackPosition(); }
    }
    if (key == "current" && !urn(m_commentTrack).isEmpty() && urn(value.toMap()) == urn(m_commentTrack)) setCommentTrack(value.toMap());
    if (key == "current") {
        if (urn(value.toMap()) != m_controlsTrack) {
            m_controlsTrack = urn(value.toMap());
            set("moments", m_moments.value(m_controlsTrack));
        }
        updateAudioRouting();
        emit soundControlsChanged();
    }
    if (key == "queue" && m_queueIds != m_undoAfterIds) set("queueUndoAvailable", false);
    if (key == "tracks") {
        if (m_collectionAppendOffset >= 0) {
            const auto added = value.toList().mid(m_collectionAppendOffset);
            m_trackModel.append(m_lastPath.startsWith("/tracks?") ? added : visibleTracks(added));
        }
        else m_trackModel.update(collectionTracks());
    }
    if (key == "tracks") emit collectionTracksChanged();
    else if (key == "playlistTracks") emit playlistRowsChanged();
    else if (key == "queue") emit queueTracksChanged();
    else if (key == "home") emit homeShelvesChanged();
    emit changed();
    if (key == "volume") emit volumeChanged();
    else if (key == "position" || key == "duration") emit progressChanged();
    else emit catalogChanged();
    if (key == "signedIn") emit signedInChanged();
    if (key == "connected" && value.toBool() && !m_pendingLink.isEmpty()) {
        const auto link = std::exchange(m_pendingLink, {});
        QTimer::singleShot(0, this, [this, link] { openLink(link); });
    }
}
void SoundCloud::fail(const QString &message) { set("countryBlockError", message == countryBlockMessage()); qWarning().noquote() << "SoundCloud operation failed:" << message; set("error", message); }
void SoundCloud::clearError() { set("serviceErrorDetails", QVariantMap{}); set("countryBlockError", false); set("error", ""); }
bool SoundCloud::loadConfig() {
    if (!m_storageReady) { fail(AuthStorage::errorMessage()); return false; }
    m_useWorker = qEnvironmentVariable("SCRIP_AUTH_MODE") != "local";
    if (m_useWorker) {
        // Публичный OAuth-идентификатор нужен браузеру для PKCE.
        m_clientId = "Tg84lXkGKCC4ALkAzLAwO4q3J0d85NKe";
        m_clientSecret.clear();
        m_redirect = "http://127.0.0.1:43821/callback";
        set("configured", true);
        return true;
    }
    const auto &obj = m_connection;
    m_clientId = qEnvironmentVariable("SOUNDCLOUD_CLIENT_ID", obj.value("client_id").toString());
    m_clientSecret = qEnvironmentVariable("SOUNDCLOUD_CLIENT_SECRET", obj.value("client_secret").toString());
    m_redirect = obj.value("redirect_uri").toString("http://127.0.0.1:43821/callback");
    set("configured", !m_clientId.isEmpty() && !m_clientSecret.isEmpty());
    return m_state.value("configured").toBool();
}
void SoundCloud::configure(const QString &id, const QString &secret, const QString &redirect) {
    if (!m_storageReady) { fail(AuthStorage::errorMessage()); return; }
    QUrl url(redirect.trimmed());
    const auto clientId = id.trimmed();
    const auto enteredSecret = secret.trimmed();
    const auto newSecret = enteredSecret.isEmpty() ? m_clientSecret.trimmed() : enteredSecret;
    if (clientId.isEmpty() || newSecret.isEmpty()) { fail(sangeTr("Укажите Client ID и Client Secret.")); return; }
    if (url.scheme() != "http" || url.host() != "127.0.0.1" || (url.port() < 1024 || url.port() > 65535) || url.path() != "/callback" || url.hasQuery() || url.hasFragment() || !url.userInfo().isEmpty()) {
        fail(sangeTr("Адрес возврата должен иметь вид http://127.0.0.1:43821/callback (порт от 1024).")); return;
    }
    const QJsonObject connection{{"client_id", clientId}, {"client_secret", newSecret}, {"redirect_uri", url.toString()}};
    if (!m_authStorage.save("connection", connection)) { storageFailure(); return; }
    m_connection = connection;
    cancelLogin(); if (!clearSession()) return; loadConfig(); clearError(); connectCatalog();
}
void SoundCloud::storageFailure() {
    m_storageReady = false;
    set("connected", false); set("signedIn", false);
    set("status", sangeTr("Хранилище авторизации недоступно"));
    fail(AuthStorage::errorMessage());
}
bool SoundCloud::saveSession(const QString &access, const QString &refresh, qint64 expires, bool userSession) {
    return m_authStorage.save("session", {{"client_id", m_clientId}, {"access_token", access}, {"refresh_token", refresh},
        {"expires_at", expires}, {"user_session", userSession}});
}
void SoundCloud::token(const QUrlQuery &form, bool basic, TokenFlow flow, std::function<void()> done, TokenFailure failed, int loginEpoch) {
    const auto wait = m_rateUntil.value("oauth") - m_requestNow();
    if (wait > 0) {
        deferRequest(wait, [=, this] {
            if (loginEpoch < 0 || loginEpoch == m_loginEpoch) token(form, basic, flow, done, failed, loginEpoch);
        });
        return;
    }
    QNetworkRequest request{QUrl(m_useWorker ? "https://scrip-auth.scrip-desktop-aca3d9.workers.dev/oauth/token"
                                            : "https://secure.soundcloud.com/oauth/token")};
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    request.setRawHeader("Accept", "application/json"); request.setTransferTimeout(20000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    if (basic && !m_useWorker) request.setRawHeader("Authorization", "Basic " + (m_clientId + ":" + m_clientSecret).toUtf8().toBase64());
    auto *reply = m_network->post(request, form.query(QUrl::FullyEncoded).toUtf8().replace("+", "%2B"));
    const int epoch = m_epoch;
    auto handled = std::make_shared<bool>(false);
    connect(reply, &QNetworkReply::finished, this, [this, reply, done, failed, epoch, loginEpoch, flow, handled] {
        reply->deleteLater(); if (epoch != m_epoch || (loginEpoch >= 0 && loginEpoch != m_loginEpoch)) return;
        if (std::exchange(*handled, true)) return;
        observeRate(reply, "oauth");
        const bool countryDenied = countryBlockedReply(reply);
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(reply->readAll(), &parseError);
        const auto obj = document.object();
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QVariantMap details;
        if (code < 200 || code >= 300 || reply->error() != QNetworkReply::NoError) {
            details = {{"httpStatus", code}, {"networkError", int(reply->error())}};
            static const QSet<QString> oauthCodes{"invalid_request", "invalid_client", "invalid_grant", "unauthorized_client",
                "unsupported_grant_type", "invalid_scope", "access_denied", "server_error", "temporarily_unavailable"};
            const auto serviceCode = obj.value("error").toString();
            // Only standard OAuth errors may expose a bounded human-readable
            // description. Mixed credential/error responses never enter UI state.
            if (oauthCodes.contains(serviceCode)) {
                details["serviceCode"] = serviceCode;
                const auto message = obj.value("error_description").toString().left(2048);
                bool sensitive = false;
                for (const auto *field : {"access_token", "refresh_token", "client_secret", "id_token", "code"})
                    sensitive |= obj.contains(field);
                for (const auto &secret : {m_clientSecret, m_access, m_refresh})
                    sensitive |= !secret.isEmpty() && message.contains(secret);
                static const QRegularExpression credential("access_token|refresh_token|client_secret|authorization|bearer\\s", QRegularExpression::CaseInsensitiveOption);
                sensitive |= credential.match(message).hasMatch();
                if (!sensitive) details["serviceMessage"] = message;
            }
        }
        set("serviceErrorDetails", details);
        const QString access = obj.value("access_token").toString();
        const QString refresh = obj.value("refresh_token").toString();
        if (reply->error() != QNetworkReply::NoError || code < 200 || code >= 300
            || parseError.error != QJsonParseError::NoError || !document.isObject() || access.isEmpty()
            || (flow != TokenFlow::ClientCredentials && refresh.isEmpty())) {
            QString message = countryDenied ? countryBlockMessage() : code == 0 ? sangeTr("Плохое соединение с интернетом. Проверьте сеть и повторите подключение.") : code == 429 ? sangeTr("Лимит входов SoundCloud. Подождите перед повторной попыткой.")
                : QString(sangeTr("SoundCloud не выдал токен (HTTP %1). Проверьте ключи, адрес возврата и доступ к сети.")).arg(code);
            if (code >= 200 && code < 300) message = sangeTr("SoundCloud вернул неполный ответ авторизации. Повторите подключение.");
            m_refreshing = false;
            if (flow == TokenFlow::Refresh && (code == 400 || code == 401)
                && obj.value("error").toString() == "invalid_grant") {
                message = sangeTr("Сессия истекла. Войдите в SoundCloud снова.");
                m_access.clear(); m_refresh.clear();
                m_expires = 0; m_userSession = false;
                if (!m_authStorage.remove("session", m_sessionPath)) {
                    message = AuthStorage::errorMessage();
                    const bool quarantined = m_authStorage.save("session", {{"client_id", m_clientId},
                        {"access_token", ""}, {"refresh_token", ""}, {"expires_at", 0}, {"user_session", false}});
                    if (!quarantined) m_storageReady = false;
                }
                ++m_epoch; m_reads.clear();
                ++m_listing; ++m_homeGeneration;
                set("profile", QVariantMap{}); set("tracks", QVariantList{});
                set("home", QVariantList{}); set("homeBusy", false); set("homeError", "");
                set("destinations", QVariantList{}); set("destinationNext", "");
                set("loadingDestinations", false); set("savingTrack", false); set("busy", false);
                set("connected", false); set("signedIn", false); set("status", sangeTr("Войдите в SoundCloud"));
            }
            if (failed) failed(message); else fail(message);
            return;
        }
        const qint64 expires = QDateTime::currentSecsSinceEpoch() + obj.value("expires_in").toInt(3600);
        const bool userSession = flow == TokenFlow::AuthorizationCode ? true
            : flow == TokenFlow::ClientCredentials ? false : m_userSession;
        if (!saveSession(access, refresh, expires, userSession)) {
            m_refreshing = false;
            const auto message = AuthStorage::errorMessage();
            if (!m_authStorage.consistent()) {
                ++m_epoch; m_reads.clear(); ++m_listing; ++m_homeGeneration;
                m_access.clear(); m_refresh.clear(); m_expires = 0; m_userSession = false;
                m_storageReady = false;
                set("connected", false); set("signedIn", false); set("busy", false);
                set("homeBusy", false); set("loadingDestinations", false); set("savingTrack", false);
            }
            fail(message);
            if (failed) failed(message);
            return;
        }
        if (flow == TokenFlow::AuthorizationCode) {
            m_previewOnlyTracks.clear();
            ++m_epoch; m_reads.clear();
            const auto track = m_comments.value("track").toString();
            ++m_commentsGeneration; m_commentsNext.clear(); m_commentsPages.clear(); m_comments.clear(); emit commentsChanged();
            if (!track.isEmpty()) QTimer::singleShot(0, this, [this, track] { loadComments(track); });
        }
        m_access = access; m_refresh = refresh; m_expires = expires; m_userSession = userSession;
        if (flow != TokenFlow::AuthorizationCode) {
            set("connected", true); set("signedIn", m_userSession);
            set("status", m_userSession ? sangeTr("Аккаунт подключён") : sangeTr("Публичный каталог подключён"));
        }
        done();
    });
}
void SoundCloud::ensureToken(std::function<void()> continuation, TokenFailure failed) {
    const auto reject = [this, &failed](const QString &message) { if (failed) failed(message); else fail(message); };
    if (!m_storageReady) { reject(AuthStorage::errorMessage()); return; }
    if (!m_access.isEmpty() && QDateTime::currentSecsSinceEpoch() < m_expires - 60) { continuation(); return; }
    if (m_state.value("authBusy").toBool()) { reject(sangeTr("Вход в SoundCloud ещё выполняется.")); return; }
    if (!m_state.value("configured").toBool()) { reject(sangeTr("Сначала настройте подключение к SoundCloud.")); return; }
    if (m_useWorker && m_refresh.isEmpty()) { reject(sangeTr("Войдите в SoundCloud.")); return; }
    m_waiting.append({continuation, std::move(failed)});
    if (m_refreshing) return;
    m_refreshing = true;
    QUrlQuery form;
    const bool basic = m_refresh.isEmpty();
    TokenFlow flow;
    if (basic) { flow = TokenFlow::ClientCredentials; form.addQueryItem("grant_type", "client_credentials"); }
    else {
        flow = TokenFlow::Refresh;
        form.addQueryItem("grant_type", "refresh_token"); form.addQueryItem("refresh_token", m_refresh);
        if (!m_useWorker) { form.addQueryItem("client_id", m_clientId); form.addQueryItem("client_secret", m_clientSecret); }
    }
    token(form, basic, flow, [this] {
        m_refreshing = false;
        const int epoch = m_epoch;
        auto waiting = std::exchange(m_waiting, {});
        for (auto &task : waiting) {
            if (epoch != m_epoch) break;
            if (task.continuation) task.continuation();
        }
    }, [this](QString message) {
        m_refreshing = false;
        const int epoch = m_epoch;
        auto waiting = std::exchange(m_waiting, {});
        for (auto &task : waiting) {
            if (epoch != m_epoch) break;
            if (task.failed) task.failed(message);
            else fail(message);
        }
    });
}
QString SoundCloud::rateGroup(const QUrl &url, const QByteArray &method) const {
    const auto path = url.path();
    if (path.contains("/stream")) return QStringLiteral("streams");
    if (path.startsWith("/likes/") || path.contains("/likes/") || path.endsWith("/favorites")) return QStringLiteral("likes");
    if (path.startsWith("/reposts/") && (method == "POST" || method == "DELETE")) return QStringLiteral("reposts");
    if (path.endsWith("/download")) return QStringLiteral("downloads");
    if (method == "GET" && (path == "/tracks" || path == "/users" || path == "/playlists" || path.startsWith("/search"))) return QStringLiteral("search");
    return QStringLiteral("api");
}
qint64 SoundCloud::rateDeadline(const QString &group) const {
    // A known general cooldown also applies to routes with a narrower quota.
    return qMax(m_rateUntil.value("api"), m_rateUntil.value(group));
}
void SoundCloud::deferRequest(qint64 delay, std::function<void()> operation) {
    const int epoch = m_epoch;
    const QPointer<SoundCloud> owner(this);
    auto guarded = [owner, epoch, operation] { if (owner && epoch == owner->m_epoch) operation(); };
    if (m_requestLater) m_requestLater(delay, guarded);
    else QTimer::singleShot(int(qMin(delay, qint64(std::numeric_limits<int>::max()))), this, guarded);
}
void SoundCloud::observeRate(QNetworkReply *reply, const QString &groupOverride) {
    const qint64 now = m_requestNow();
    auto header = [reply](const QByteArray &name) {
        for (const auto &pair : reply->rawHeaderPairs())
            if (pair.first.compare(name, Qt::CaseInsensitive) == 0) return pair.second.trimmed();
        return QByteArray{};
    };
    bool ok = false;
    const auto remaining = header("X-Ratelimit-Remaining").toLongLong(&ok);
    const bool exhausted = ok && remaining == 0;
    qint64 until = 0;
    if (exhausted || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 429) {
        const auto reset = header("X-Ratelimit-Reset").toLongLong(&ok);
        if (ok && reset > 0 && reset <= std::numeric_limits<qint64>::max() / 1000) until = reset * 1000;
    }
    const auto after = header("Retry-After");
    const auto seconds = after.toLongLong(&ok);
    if (ok && seconds >= 0 && seconds < (std::numeric_limits<qint64>::max() - now) / 1000)
        until = qMax(until, now + seconds * 1000);
    else if (!after.isEmpty()) {
        const auto date = QDateTime::fromString(QString::fromLatin1(after), Qt::RFC2822Date);
        if (date.isValid()) until = qMax(until, date.toMSecsSinceEpoch());
    }
    if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 429 && until <= now)
        until = now + 1000; // Backoff when the server supplies no usable deadline, not a quota.
    const auto group = groupOverride.isEmpty() ? rateGroup(reply->url()) : groupOverride;
    m_rateUntil[group] = qMax(m_rateUntil.value(group), until);
}
void SoundCloud::request(const QString &path, Callback done, const QByteArray &method, const QJsonObject &body, bool retry, TokenFailure failed, std::function<void()> started, int redirects, bool background) {
    const QUrl url(path.startsWith('/') ? "https://api.soundcloud.com" + path : path);
    // Include session/account generations and all parameters; never share mutations.
    const QString key = QString::number(m_epoch) + ':' + QString::number(m_playlistOperationGeneration) + ':' + url.toString(QUrl::FullyEncoded)
        + ':' + QString::fromLatin1(QJsonDocument(body).toJson(QJsonDocument::Compact))
        + ':' + QString::number(m_engagementRevision)
        + ':' + QString::number(retry) + ':' + QString::number(background)
        + (background && rateGroup(url) == "streams" ? ':' + QString::number(m_preloadGeneration) : QString{});
    if (method != "GET") { requestAttempt(path, done, method, body, retry, failed, started, redirects, 0, background); return; }
    if (m_reads.contains(key)) { m_reads[key]->append({done, failed}); return; }
    auto waiters = std::make_shared<QList<ReadWaiter>>();
    waiters->append({done, failed});
    m_reads.insert(key, waiters);
    const int epoch = m_epoch;
    const auto revision = m_engagementRevision;
    const bool writing = !m_state.value("likePending").toMap().isEmpty()
        || !m_state.value("engagementPending").toMap().isEmpty();
    auto success = [this, key, epoch, waiters, revision, writing](QJsonDocument doc) {
        m_reads.remove(key);
        if (epoch == m_epoch && revision == m_engagementRevision && !writing)
            acceptEngagementCounts(doc);
        for (const auto &waiter : *waiters) { if (epoch != m_epoch) break; if (waiter.done) waiter.done(doc); }
    };
    auto failure = [this, key, waiters](QString message) {
        m_reads.remove(key);
        // Invalid refresh deliberately advances the session epoch before failing its waiters.
        const int failureEpoch = m_epoch;
        for (const auto &waiter : *waiters) {
            if (failureEpoch != m_epoch) break;
            if (waiter.failed) waiter.failed(message); else fail(message);
        }
    };
    requestAttempt(path, success, method, body, retry, failure, started, redirects, 0, background);
}
QUrl SoundCloud::apiTransport(const QUrl &url) const {
    if (!m_state.value("relayEnabled").toBool() || url.host() != "api.soundcloud.com") return url;
    QUrl transport = url;
    transport.setHost("scrip-auth.scrip-desktop-aca3d9.workers.dev");
    transport.setPath("/api" + url.path());
    return transport;
}
void SoundCloud::requestAttempt(const QString &path, Callback done, const QByteArray &method, const QJsonObject &body, bool retry, std::function<void(QString)> failed, std::function<void()> started, int redirects, int attempt, bool background) {
    QUrl url(path.startsWith('/') ? "https://api.soundcloud.com" + path : path);
    if (url.scheme() != "https" || url.host() != "api.soundcloud.com" || (url.port() != -1 && url.port() != 443) || !url.userInfo().isEmpty()) { if (failed) failed(sangeTr("API вернул недопустимый адрес.")); else fail(sangeTr("API вернул недопустимый адрес.")); return; }
    const auto wait = rateDeadline(rateGroup(url, method)) - m_requestNow();
    if (background && (wait > 0 || (m_startupPending && !m_startupSourceSet))) {
        if (failed) failed(sangeTr("Фоновая загрузка отложена. Повторите позже."));
        return;
    }
    if (wait > 0) {
        deferRequest(wait, [=, this] { requestAttempt(path, done, method, body, retry, failed, started, redirects, attempt, background); });
        return;
    }
    const int preloadGeneration = m_preloadGeneration;
    const bool preloadRequest = background && rateGroup(url, method) == "streams";
    const int requestEpoch = m_epoch;
    ensureToken([this, url, path, done, method, body, retry, failed, started, redirects, requestEpoch, attempt, background, preloadGeneration, preloadRequest] {
        if (requestEpoch != m_epoch) return;
        if (preloadRequest && (preloadGeneration != m_preloadGeneration || !preloadAllowed())) {
            if (failed) failed({});
            return;
        }
        if (rateDeadline(rateGroup(url, method)) > m_requestNow() || (background && m_startupPending && !m_startupSourceSet)) {
            requestAttempt(path, done, method, body, retry, failed, started, redirects, attempt, background); return;
        }
        if (started) started();
        QNetworkRequest req(apiTransport(url));
        req.setHeader(QNetworkRequest::UserAgentHeader, "Sange/" + QCoreApplication::applicationVersion());
        req.setRawHeader("Authorization", "OAuth " + m_access.toUtf8());
        req.setPriority(rateGroup(url) == "streams" && !background ? QNetworkRequest::HighPriority : background ? QNetworkRequest::LowPriority : QNetworkRequest::NormalPriority);
        req.setRawHeader("Accept", "application/json"); req.setTransferTimeout(25000);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        auto *reply = m_network->sendCustomRequest(req, method, body.isEmpty() ? QByteArray{} : QJsonDocument(body).toJson(QJsonDocument::Compact));
        if (preloadRequest) m_preloadReply = reply;
        const int epoch = m_epoch;
        auto handled = std::make_shared<bool>(false);
        connect(reply, &QNetworkReply::finished, this, [=, this] {
            reply->deleteLater(); if (epoch != m_epoch) return;
            if (std::exchange(*handled, true)) return;
            observeRate(reply, rateGroup(url, method));
            int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            set("serviceErrorDetails", status >= 200 && status < 300 && reply->error() == QNetworkReply::NoError ? QVariantMap{} :
                QVariantMap{{"httpStatus", status}, {"networkError", int(reply->error())}});
            if (reply->error() != QNetworkReply::NoError || status >= 400)
                qWarning() << "SoundCloud request failed; HTTP=" << status << "network=" << int(reply->error()) << "attempt=" << attempt;
            if (countryBlockedReply(reply)) {
                set("connectionCountryBlocked", true); set("connectionIssue", true);
                const QString message = countryBlockMessage();
                if (failed) failed(message); else fail(message);
                return;
            }
            if (status == 401 && retry && !m_refresh.isEmpty()) {
                // A delayed response may belong to the token we have already rotated.
                if (req.rawHeader("Authorization") == "OAuth " + m_access.toUtf8()) m_expires = 0;
                requestAttempt(path, done, method, body, false, failed, started, redirects, attempt, background);
                return;
            }
            if (status == 302 && method == "GET" && (path.startsWith("/resolve?") || path.startsWith("https://api.soundcloud.com/resolve?")) && redirects == 0) {
                const auto location = reply->url().resolved(reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl());
                requestAttempt(location.toString(QUrl::FullyEncoded), done, method, {}, retry, failed, started, redirects + 1, attempt, background);
                return;
            }
            const bool transient = status == 429 || status == 502 || status == 503 || status == 504
                || (status == 0 && (reply->error() == QNetworkReply::TimeoutError
                    || reply->error() == QNetworkReply::TemporaryNetworkFailureError
                    || reply->error() == QNetworkReply::RemoteHostClosedError));
            if (method == "GET" && !background && transient && attempt < 2) {
                deferRequest(qMax(qint64(500 * (1 << attempt)), rateDeadline(rateGroup(url, method)) - m_requestNow()),
                    [=, this] { requestAttempt(path, done, method, body, retry, failed, started, redirects, attempt + 1, background); });
                return;
            }
            if (reply->error() != QNetworkReply::NoError || status >= 300) {
                const QString message = status == 429 ? sangeTr("SoundCloud ограничил запросы. Повторите позже.") : status == 403 ? sangeTr("SoundCloud ограничил доступ к этому действию или треку.") : status == 404 ? sangeTr("SoundCloud не нашёл этот ресурс.") : status == 401 ? sangeTr("Сессия истекла. Подключитесь заново.") : reply->error() == QNetworkReply::TimeoutError ? sangeTr("Время ожидания SoundCloud истекло. Проверьте сеть и повторите.") : QString(sangeTr("Не удалось выполнить запрос. Проверьте сеть и повторите."));
                if (failed) failed(message); else fail(message);
                return;
            }
            const QByteArray bytes = reply->readAll(); QJsonParseError error;
            auto doc = QJsonDocument::fromJson(bytes, &error);
            if (!bytes.isEmpty() && error.error != QJsonParseError::NoError) { if (failed) failed(sangeTr("SoundCloud вернул некорректный ответ.")); else fail(sangeTr("SoundCloud вернул некорректный ответ.")); return; }
            done(doc);
        });
    }, [this, failed](QString message) { if (failed) failed(message); else fail(message); });
}
void SoundCloud::updateComments(const QString &key, const QVariant &value) {
    if (m_comments.value(key) == value) return;
    m_comments[key] = value;
    emit commentsChanged();
}

void SoundCloud::setCommentTrack(const QVariantMap &track) {
    if (m_commentTrack == track) return;
    const bool hidden = track.value("reveal_comments").isValid() && !track.value("reveal_comments").isNull() && !track.value("reveal_comments").toBool();
    const bool changed = urn(track) != urn(m_commentTrack) || hidden != m_comments.value("hidden").toBool();
    m_commentTrack = track;
    if (changed) {
        ++m_commentsGeneration; m_commentsNext.clear(); m_commentsPages.clear();
        m_comments = {{"track", urn(track)}, {"items", QVariantList{}}, {"loaded", hidden}, {"hidden", hidden}};
    }
    m_comments["canPost"] = !(track.value("commentable").isValid() && !track.value("commentable").isNull() && !track.value("commentable").toBool());
    emit commentsChanged();
}

void SoundCloud::loadComments(const QString &track, bool append, bool force) {
    static const QRegularExpression validTrack("^soundcloud:tracks:[0-9]+$");
    if (!validTrack.match(track).hasMatch()) {
        m_commentTrack.clear(); ++m_commentsGeneration; m_commentsNext.clear(); m_commentsPages.clear(); m_comments.clear(); emit commentsChanged(); return;
    }
    if (track != urn(m_commentTrack)) {
        const auto current = m_state.value("current").toMap();
        if (urn(current) == track) setCommentTrack(current);
        else for (const auto &entry : m_state.value("tracks").toList()) {
            if (urn(entry.toMap()) == track) { setCommentTrack(entry.toMap()); break; }
        }
    }
    if (track == urn(m_commentTrack) && m_comments.value("hidden").toBool()) return;
    const bool same = m_comments.value("track").toString() == track;
    if (same && m_comments.value("sending").toBool()) return;
    if (append && (!same || m_commentsNext.isEmpty() || m_comments.value("busy").toBool())) return;
    if (!append && same && !force && (m_comments.value("loaded").toBool() || m_comments.value("busy").toBool())) return;
    const auto path = append ? m_commentsNext : apiPath("tracks", track) + "/comments?limit=200&linked_partitioning=true";
    if (!append) {
        ++m_commentsGeneration; m_commentsNext.clear(); m_commentsPages.clear();
        m_comments = {{"track", track}, {"items", QVariantList{}}, {"busy", true}, {"loaded", false}, {"sending", false}};
        emit commentsChanged();
    } else updateComments("busy", true);
    updateComments("error", "");
    const int generation = m_commentsGeneration;
    m_commentsPages.insert(QUrl(path.startsWith('/') ? "https://api.soundcloud.com" + path : path).toString());
    request(path, [this, generation, path](QJsonDocument doc) {
        if (generation != m_commentsGeneration) return;
        auto list = m_comments.value("items").toList();
        QSet<QString> seen;
        for (const auto &entry : list) seen.insert(entry.toMap().value("urn").toString());
        const auto collection = doc.isArray() ? doc.array() : doc.object().value("collection").toArray();
        for (const auto &entry : collection) {
            auto comment = entry.toObject().toVariantMap();
            auto id = comment.value("urn").toString();
            if (id.isEmpty() && comment.contains("id")) { id = "soundcloud:comments:" + comment.value("id").toString(); comment["urn"] = id; }
            if (id.isEmpty() || seen.contains(id)) continue;
            seen.insert(id);
            bool ok = false;
            const auto time = comment.value("timestamp").toString().toDouble(&ok);
            comment["timestamp"] = ok && std::isfinite(time) && time >= 0 && time < 86400000 ? qint64(time) : qint64(-1);
            list.append(comment);
        }
        const auto next = doc.object().value("next_href").toString();
        const QUrl nextUrl(next);
        // Pagination must stay on this track's comments endpoint.
        m_commentsNext = !m_commentsPages.contains(nextUrl.toString()) && nextUrl.scheme() == "https" && nextUrl.host() == "api.soundcloud.com"
            && nextUrl.path() == QUrl(path.startsWith('/') ? "https://api.soundcloud.com" + path : path).path()
            && nextUrl.userInfo().isEmpty() && (nextUrl.port() == -1 || nextUrl.port() == 443) ? next : QString{};
        updateComments("items", list); updateComments("hasMore", !m_commentsNext.isEmpty());
        updateComments("loaded", true); updateComments("busy", false);
    }, "GET", {}, true, [this, generation](QString message) {
        if (generation != m_commentsGeneration) return;
        updateComments("error", message); updateComments("busy", false);
    });
}

void SoundCloud::postComment(const QString &track, const QString &body, qint64 timestamp) {
    const auto text = body.trimmed();
    if ((track == urn(m_commentTrack) && m_commentTrack.value("commentable").isValid() && !m_commentTrack.value("commentable").isNull() && !m_commentTrack.value("commentable").toBool()) || !signedIn() || track != m_comments.value("track").toString() || text.isEmpty()
        || text.size() > 1000 || m_comments.value("sending").toBool()) return;
    QJsonObject comment{{"body", text}};
    if (timestamp >= 0) comment.insert("timestamp", double(timestamp));
    const int generation = m_commentsGeneration;
    updateComments("sending", true); updateComments("postError", "");
    // Retrying POST after an ambiguous failure could publish a duplicate.
    request(apiPath("tracks", track) + "/comments", [this, generation, track](QJsonDocument doc) {
        if (generation != m_commentsGeneration) return;
        auto entry = doc.object().toVariantMap();
        bool ok = false; const auto time = entry.value("timestamp").toString().toDouble(&ok);
        entry["timestamp"] = ok && std::isfinite(time) && time >= 0 && time < 86400000 ? qint64(time) : qint64(-1);
        if (!entry.contains("user")) entry["user"] = m_state.value("profile");
        auto list = m_comments.value("items").toList(); if (!m_comments.value("hidden").toBool()) list.prepend(entry);
        updateComments("items", list); updateComments("sending", false); emit commentPosted(track);
    }, "POST", {{"comment", comment}}, false, [this, generation](QString message) {
        if (generation != m_commentsGeneration) return;
        updateComments("sending", false); updateComments("postError", message);
    });
}

void SoundCloud::setRelayEnabled(bool enabled) {
    if (m_state.value("relayEnabled").toBool() == enabled) return;
    QSettings().setValue("network/apiRelay", enabled);
    m_network->clearConnectionCache();
    set("relayEnabled", enabled);
}
void SoundCloud::connectCatalog() {
    if (m_refreshing || m_state.value("authBusy").toBool()) return;
    // A saved account remains signed in while its token is checked over the network.
    set("signedIn", m_userSession && (!m_access.isEmpty() || !m_refresh.isEmpty()));
    clearError(); set("busy", true);
    ensureToken([this] { set("connected", true); set("signedIn", m_userSession); set("busy", false); set("status", m_userSession ? sangeTr("Аккаунт подключён") : sangeTr("Публичный каталог подключён")); if (m_userSession) { profile(); browse("likes"); } else { tryRestoreAndroidTrack(); browse("tracks", ""); } }, [this](QString message) { set("busy", false); fail(message); });
}
void SoundCloud::profile() { request("/me", [this](QJsonDocument d) {
    const auto profile = d.object().toVariantMap();
    if (urn(profile) != urn(m_state.value("profile").toMap())) {
        m_likedTracks.clear(); m_likeOverrides.clear(); m_likePages.clear(); m_firstLikes = {}; m_likesComplete = false;
    }
    set("profile", profile); restorePlayback(profile);
    if (signedIn()) { m_likedTracks.clear(); m_likesComplete = false; m_likePages.clear(); m_firstLikes = {}; syncLikes(); }
}); }
QVariantMap SoundCloud::withLikeState(QVariantMap track) const {
    const auto id = urn(track);
    if (m_previewOnlyTracks.contains(id) && track.value("access").toString() != "preview") track["access"] = "preview";
    const auto counts = m_state.value("engagementCounts").toMap().value(id).toMap();
    for (auto it = counts.begin(); it != counts.end(); ++it) if (track.value(it.key()) != it.value()) track[it.key()] = it.value();
    if (!id.startsWith("soundcloud:tracks:")) return track;
    if (m_likeOverrides.contains(id)) {
        if (track.value("user_favorite") != QVariant(m_likeOverrides.value(id))) track["user_favorite"] = m_likeOverrides.value(id);
    } else if (m_likesComplete || m_likedTracks.contains(id)) {
        if (track.value("user_favorite") != QVariant(m_likedTracks.contains(id))) track["user_favorite"] = m_likedTracks.contains(id);
    }
    return track;
}
QVariantList SoundCloud::withLikeStates(QVariantList tracks) const {
    for (auto &entry : tracks) entry = withLikeState(entry.toMap());
    return tracks;
}
void SoundCloud::refreshLikeStates(const QSet<QString> &changed) {
    // Index cached rows once, extending the index only as pages are appended.
    // A final complete sync still resolves previously unknown dislikes.
    for (auto &listing : m_listings) {
        if (changed.isEmpty()) { listing.tracks = withLikeStates(listing.tracks); continue; }
        for (; listing.indexedCount < listing.tracks.size(); ++listing.indexedCount)
            listing.positions[urn(listing.tracks[listing.indexedCount].toMap())].append(listing.indexedCount);
        for (const auto &id : changed) for (int i : listing.positions.value(id)) {
            const auto before = listing.tracks[i].toMap(), after = withLikeState(before);
            if (before != after) listing.tracks[i] = after;
        }
    }
    if (!changed.isEmpty()) {
        auto update = [this, &changed](QVariantList rows) {
            bool modified = false;
            for (int i = 0; i < rows.size(); ++i) {
                const auto item = rows[i].toMap();
                if (!changed.contains(urn(item))) continue;
                const auto next = withLikeState(item);
                if (next != item) { rows[i] = next; modified = true; }
            }
            return qMakePair(rows, modified);
        };
        for (const auto *key : {"tracks", "queue", "playlistTracks"}) {
            const auto result = update(m_state.value(key).toList());
            if (result.second) set(key, result.first);
        }
        const auto current = m_state.value("current").toMap();
        if (changed.contains(urn(current))) set("current", current);
        auto shelves = m_state.value("home").toList(); bool modified = false;
        for (auto &value : shelves) {
            auto shelf = value.toMap(); const auto result = update(shelf.value("tracks").toList());
            if (result.second) { shelf["tracks"] = result.first; value = shelf; modified = true; }
        }
        if (modified) set("home", shelves);
        return;
    }
    set("tracks", m_state.value("tracks")); set("queue", m_queue);
    set("current", m_state.value("current")); set("home", m_state.value("home"));
    set("playlistTracks", m_state.value("playlistTracks"));
}
void SoundCloud::readLikes(Callback done, TokenFailure failed) {
    if (!m_firstLikes.isNull()) { done(m_firstLikes); return; }
    const int generation = m_likeGeneration, revision = m_likeRevision;
    request("/me/likes/tracks?limit=200&linked_partitioning=true", [this, generation, revision, done, failed](QJsonDocument doc) {
        if (generation != m_likeGeneration) return;
        if (!doc.isArray() && !doc.object().value("collection").isArray()) {
            if (failed) failed(sangeTr("SoundCloud вернул некорректный список лайков.")); else fail(sangeTr("SoundCloud вернул некорректный список лайков."));
            return;
        }
        if (revision == m_likeRevision) m_firstLikes = doc;
        done(doc);
    }, "GET", {}, true, failed);
}
void SoundCloud::syncLikes(const QString &path) {
    if (!signedIn() || m_likePages.contains(path)) return;
    m_likePages.insert(path);
    const int generation = m_likeGeneration;
    auto done = [this, path, generation](QJsonDocument doc) {
        if (generation != m_likeGeneration) return;
        // A malformed success response must not turn unknown likes into dislikes.
        if (!doc.isArray() && !doc.object().value("collection").isArray()) { m_likePages.remove(path); return; }
        QSet<QString> changed;
        for (const auto &entry : items(doc)) {
            const auto id = urn(entry.toMap());
            if (!m_likedTracks.contains(id)) changed.insert(id);
            m_likedTracks.insert(id);
        }
        const auto next = doc.object().value("next_href").toString();
        m_likesComplete = next.isEmpty();
        if (m_likesComplete) refreshLikeStates();
        else if (!changed.isEmpty()) refreshLikeStates(changed);
        if (!next.isEmpty()) syncLikes(next);
    };
    auto failed = [this, path, generation](QString) { if (generation == m_likeGeneration) m_likePages.clear(); };
    if (path == "/me/likes/tracks?limit=200&linked_partitioning=true") readLikes(done, failed);
    else request(path, done, "GET", {}, true, failed);
}
void SoundCloud::savePlayback() {
    const QString account = urn(m_state.value("profile").toMap());
    if (!m_restoreChecked || account.isEmpty() || !signedIn()) return;
    QSettings settings;
    if (m_queueIndex < 0 || m_queueIndex >= m_queue.size() || m_state.value("current").toMap().isEmpty()) {
        settings.remove("playback/session"); settings.remove("playback/position"); return;
    }
    syncQueueOrder();
    if (m_waveMode.isEmpty()) nextQueueIndex();
    const QVariantMap snapshot{{"order", queueOrderSnapshot()}, {"repeatMode", m_state.value("repeatMode")}, {"shuffle", m_state.value("shuffle")}, {"account", account}, {"queue", m_queue}, {"index", m_queueIndex},
                               {"position", m_state.value("position")}, {"waveMode", m_waveMode},
                               {"waveNext", m_waveNext}, {"waveSeeds", m_waveSeeds}, {"waveFamiliar", m_familiarTracks}, {"waveCandidates", m_waveCandidates},
                               {"waveRelatedNext", m_waveRelatedNext}, {"waveLoadSeeds", m_waveLoadSeeds},
                               {"waveSeedIndex", m_waveSeedIndex}, {"waveSourcePolicy", 1}, {"waveSeen", QStringList(m_waveSeen.values())}};
    const auto serialized = QJsonDocument::fromVariant(snapshot).toJson(QJsonDocument::Compact);
    if (!m_waveMode.isEmpty()) settings.setValue("playback/waves/" + m_waveMode, serialized);
    settings.setValue("playback/session", serialized);
    savePlaybackPosition();
}
void SoundCloud::savePlaybackPosition() {
    QElapsedTimer elapsed;
    const bool measure = qEnvironmentVariableIntValue("SCRIP_PERF") == 1;
    if (measure) elapsed.start();
    const auto report = qScopeGuard([&] {
        if (measure && elapsed.elapsed() >= 10) {
            std::fprintf(stderr, "SCripPerf save_position_ms=%lld\n", static_cast<long long>(elapsed.elapsed()));
            std::fflush(stderr);
        }
    });
    const auto account = urn(m_state.value("profile").toMap());
    const auto track = urn(m_state.value("current").toMap());
    if (!m_restoreChecked || !signedIn() || account.isEmpty() || track.isEmpty()) return;
    const QVariantMap position{{"account", account}, {"track", track}, {"position", m_state.value("position")}};
    m_progressStore.submit(progressPath(), position, m_waveMode);
}
void SoundCloud::restorePlayback(const QVariantMap &profile) {
    if (m_restoreChecked) return;
    m_restoreChecked = true;
    const auto snapshot = QJsonDocument::fromJson(QSettings().value("playback/session").toByteArray()).object().toVariantMap();
    if (urn(profile).isEmpty() || snapshot.value("account").toString() != urn(profile) || m_playGeneration != 0) {
        m_androidRestorePending = false; m_androidRestoreTrack.clear(); return;
    }
    const auto queue = snapshot.value("queue").toList();
    const int index = snapshot.value("index", -1).toInt();
    if (index < 0 || index >= queue.size() || queue.size() > 10000
        || std::any_of(queue.cbegin(), queue.cend(), [](const QVariant &track) {
            return !urn(track.toMap()).startsWith("soundcloud:tracks:");
        })) {
        // The Android fallback has no account identifier to validate against a corrupt snapshot.
        m_androidRestorePending = false; m_androidRestoreTrack.clear();
        set("restoreCleared", true);
        return;
    }
    m_androidRestorePending = false; m_androidRestoreTrack.clear(); m_snapshotPlayback = true;
    m_queue = queue; m_queueIndex = index;
    restoreQueueOrder(snapshot.value("order").toMap());
    if (snapshot.contains("repeatMode") || snapshot.contains("repeat")) {
        const int mode = qBound(0, snapshot.value("repeatMode", snapshot.value("repeat").toBool() ? 1 : 0).toInt(), 2);
        set("repeatMode", mode); set("repeat", mode == 1); QSettings().setValue("player/repeatMode", mode);
    }
    if (snapshot.contains("shuffle")) { set("shuffle", snapshot.value("shuffle").toBool()); QSettings().setValue("player/shuffle", m_state.value("shuffle")); }
    restoreWaveState(snapshot);
    pruneRecommendations(false);
    const bool skippedPreview = previewHidden(queue[index].toMap());
    prunePreviewQueue();
    set("queue", m_queue); set("queueIndex", m_queueIndex);
    if (m_queueIndex < 0 || m_queueIndex >= m_queue.size()) return;
    const auto track = m_queue[m_queueIndex].toMap();
    auto savedPosition = readProgress().value("current").toObject().toVariantMap();
    if (savedPosition.isEmpty())
        savedPosition = QJsonDocument::fromJson(QSettings().value("playback/position").toByteArray()).object().toVariantMap();
    const bool sameTrack = savedPosition.value("account").toString() == urn(profile) && savedPosition.value("track").toString() == urn(track);
    m_restorePosition = skippedPreview ? 0 : qMax<qint64>(0, (sameTrack ? savedPosition.value("position") : snapshot.value("position")).toLongLong());
    set("current", track); set("duration", track.value("duration")); set("position", m_restorePosition);
}
void SoundCloud::login() { beginLogin(true); }
QUrl SoundCloud::beginLogin(bool openBrowser) {
    if (m_state.value("authBusy").toBool() || m_refreshing) return {};
    if (!m_storageReady) { fail(AuthStorage::errorMessage()); return {}; }
    if (!loadConfig()) { fail(sangeTr("Подключение ещё не настроено. См. раздел «Первое подключение» в README.")); return {}; }
    const QUrl redirect(m_redirect);
    if (redirect.scheme() != "http" || redirect.host() != "127.0.0.1" || redirect.path() != "/callback" || (redirect.port() < 1024 || redirect.port() > 65535) || redirect.hasQuery() || redirect.hasFragment() || !redirect.userInfo().isEmpty()) { fail(sangeTr("Настройте локальный адрес возврата.")); return {}; }
    m_callback.close();
    if (!m_callback.listen(QHostAddress::LocalHost, quint16(redirect.port()))) { fail(sangeTr("Порт для входа занят. Закройте второй экземпляр Sange или измените порт.")); return {}; }
    m_retryToken.clear();
    ++m_loginEpoch; clearError(); m_verifier = nonce(); m_oauthState = nonce();
    QUrl url("https://secure.soundcloud.com/authorize"); QUrlQuery query;
    query.addQueryItem("client_id", m_clientId); query.addQueryItem("redirect_uri", m_redirect);
    query.addQueryItem("response_type", "code"); query.addQueryItem("code_challenge_method", "S256"); query.addQueryItem("state", m_oauthState);
    query.addQueryItem("code_challenge", QString::fromLatin1(QCryptographicHash::hash(m_verifier.toLatin1(), QCryptographicHash::Sha256).toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals)));
    url.setQuery(query); set("authBusy", true); m_loginTimeout.start();
    set("authStep", "browser"); if (openBrowser) emit authorizationRequested(url);
    return url;
}
void SoundCloud::browserFailed() { cancelLogin(); fail(sangeTr("Не удалось открыть окно входа. Проверьте установленный браузер.")); }
void SoundCloud::cancelLogin() { ++m_loginEpoch; m_callback.close(); m_retryToken.clear(); m_loginTimeout.stop(); m_oauthState.clear(); m_verifier.clear(); set("authBusy", false); set("authStep", ""); }
void SoundCloud::callbackConnection() {
    while (m_callback.hasPendingConnections()) {
        auto *socket = m_callback.nextPendingConnection();
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        QTimer::singleShot(10000, socket, [socket] { if (!socket->property("handled").toBool()) socket->disconnectFromHost(); });
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
            QByteArray data = socket->property("request").toByteArray() + socket->readAll();
            if (data.size() > 8192) { socket->disconnectFromHost(); return; }
            socket->setProperty("request", data);
            if (!data.contains("\r\n\r\n")) return;
            if (socket->property("handled").toBool()) return; socket->setProperty("handled", true);
            auto parts = data.left(data.indexOf("\r\n")).split(' ');
            QUrl url = parts.size() > 1 ? QUrl::fromEncoded(parts[1]) : QUrl{}; QUrlQuery query(url);
            if (parts.value(0) == "GET" && url.path() == "/retry" && !m_retryToken.isEmpty()
                && query.queryItemValue("token") == m_retryToken) {
                cancelLogin();
                const QUrl authorization = beginLogin(false);
                if (!authorization.isEmpty()) {
                    socket->write("HTTP/1.1 303 See Other\r\nLocation: " + authorization.toEncoded()
                        + "\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                    socket->disconnectFromHost();
                    return;
                }
            }
            const bool valid = parts.value(0) == "GET" && url.path() == "/callback" && !m_oauthState.isEmpty() && query.queryItemValue("state") == m_oauthState;
            const bool receivedCode = !query.hasQueryItem("error") && !query.queryItemValue("code").isEmpty();
            const auto respond = [this, peer = QPointer<QTcpSocket>(socket), valid](bool success) {
                if (valid && !success) {
                    m_retryToken = nonce();
                    set("authBusy", false); set("authStep", "");
                    m_loginTimeout.start();
                }
                if (!peer || peer->state() != QAbstractSocket::ConnectedState) return;
                const auto html = callbackPage(valid, success, valid && !success ? m_retryToken : QString{});
                peer->write(QByteArray(valid && success ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 400 Bad Request\r\n") +
                    "Content-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\nContent-Length: " +
                    QByteArray::number(html.size()) + "\r\n\r\n" + html);
                peer->disconnectFromHost();
            };
            if (!valid) { respond(false); return; }
            const auto verifier = m_verifier; const int loginEpoch = m_loginEpoch;
            m_loginTimeout.stop(); m_oauthState.clear(); m_verifier.clear();
            if (!receivedCode) { respond(false); fail(sangeTr("Вход отменён в SoundCloud.")); return; }
            set("authBusy", true); set("authStep", "exchange");
            QUrlQuery form; form.addQueryItem("grant_type", "authorization_code");
            if (!m_useWorker) {
                form.addQueryItem("client_id", m_clientId);
                form.addQueryItem("client_secret", m_clientSecret); form.addQueryItem("redirect_uri", m_redirect);
            }
            form.addQueryItem("code", query.queryItemValue("code")); form.addQueryItem("code_verifier", verifier);
            token(form, false, TokenFlow::AuthorizationCode, [this, respond] {
                cancelCollectionSearch(); m_commentTrack.clear();
                m_undoQueue.clear(); set("queueUndoAvailable", false);
                resetSocialState();
                // A successful OAuth exchange commits the candidate once. Drop
                // account-scoped UI data before exposing the newly active user.
                m_listings.clear(); m_homeLoaded = false; m_restoreChecked = true; QSettings().remove("playback/session"); QSettings().remove("playback/position");
                ++m_homeGeneration; ++m_listing; ++m_playGeneration;
                set("home", QVariantList{}); set("homeBusy", false); set("homeError", "");
                set("tracks", QVariantList{}); set("profile", QVariantMap{});
                set("destinations", QVariantList{}); set("destinationNext", "");
                set("loadingDestinations", false); set("savingTrack", false); set("busy", false);
                m_queue.clear(); m_queueIndex = -1; resetQueueOrder(); set("queue", m_queue); set("queueIndex", -1);
                stopPlayback();
                QSettings().remove("playback/waves"); m_progressStore.flush(); QFile::remove(progressPath());
    m_progressStore.reset();
                set("connected", true); set("signedIn", true);
                set("authBusy", false);
                set("authStep", "");
                set("status", sangeTr("Аккаунт подключён"));
                respond(true);
                m_callback.close(); m_retryToken.clear();
                profile();
                browse("likes");
        }, [this, respond](QString message) { set("authBusy", false); set("authStep", ""); respond(false); fail(message); }, loginEpoch);
        });
    }
}
bool SoundCloud::clearSession() {
    m_previewOnlyTracks.clear();
#ifdef Q_OS_LINUX
    m_storageRetryTimer.stop();
#endif
    const bool removed = m_authStorage.remove("session", m_sessionPath);
    const bool quarantined = removed || m_authStorage.save("session", {{"client_id", m_clientId},
        {"access_token", ""}, {"refresh_token", ""}, {"expires_at", 0}, {"user_session", false}});
    cancelCollectionSearch(); m_commentTrack.clear();
    m_listings.clear(); m_homeLoaded = false; m_restoreChecked = true; QSettings().remove("playback/session"); QSettings().remove("playback/position");
    ++m_homeGeneration; set("home", QVariantList{}); set("homeBusy", false); set("homeError", "");
    set("savingTrack", false); set("loadingDestinations", false); set("destinations", QVariantList{}); set("destinationNext", "");
    stopPlayback();
    m_followPages.clear();
    set("followings", QVariantMap{}); set("followingPending", QVariantMap{});
    set("followingsReady", false); set("followingsLoading", false);
    QSettings().remove("playback/waves"); m_progressStore.flush(); QFile::remove(progressPath());
    m_progressStore.reset();
    ++m_commentsGeneration; m_commentsNext.clear(); m_commentsPages.clear(); m_comments.clear(); emit commentsChanged();
    ++m_epoch; m_reads.clear(); ++m_listing; ++m_playlistGeneration;
    m_playlistNext.clear();
    set("playlistTracks", QVariantList{}); set("playlistBusy", false); set("playlistHasMore", false); set("playlistError", "");
    m_access.clear(); m_refresh.clear(); m_expires = 0; m_userSession = false; m_refreshing = false; m_waiting.clear();
    m_queue.clear(); m_queueIndex = -1; resetQueueOrder(); m_nextHref.clear();
    set("queue", m_queue); set("queueIndex", -1); set("buffering", false); set("current", QVariantMap{}); set("tracks", QVariantList{}); set("profile", QVariantMap{});
    set("connected", false); set("signedIn", false); set("busy", false); set("hasMore", false); set("status", sangeTr("Аккаунт отключён"));
    if (!removed) {
        if (!quarantined) m_storageReady = false;
        fail(AuthStorage::errorMessage());
    }
    return removed;
}
void SoundCloud::logout() {
    cancelLogin();
    const bool revoke = m_storageReady && m_userSession && !m_access.isEmpty();
    const auto access = m_access;
    const bool cleared = clearSession();
    if (cleared) clearError();
    set("disconnectStatus", revoke ? "pending" : "local");
    if (revoke) {
        QNetworkRequest req(QUrl("https://api.soundcloud.com/disconnect"));
        req.setRawHeader("Authorization", "OAuth " + access.toUtf8());
        req.setRawHeader("Accept", "application/json");
        req.setTransferTimeout(25000);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        auto *reply = m_network->sendCustomRequest(req, "POST");
        const int epoch = m_epoch;
        connect(reply, &QNetworkReply::finished, this, [this, reply, epoch] {
            reply->deleteLater();
            if (epoch != m_epoch || signedIn()) return;
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool confirmed = reply->error() == QNetworkReply::NoError && status == 204;
            set("disconnectStatus", confirmed ? "confirmed" : "unconfirmed");
            set("status", confirmed ? sangeTr("Вы вышли. Доступ Sange отозван.") : sangeTr("Вы вышли на этом устройстве. Отзыв доступа не подтверждён."));
            if (!confirmed) fail(sangeTr("Вы вышли на этом устройстве. Не удалось подтвердить отзыв доступа. Откройте настройки подключённых приложений SoundCloud и отключите Sange."));
        });
    }
}
QString SoundCloud::urn(const QVariantMap &item) { return item.value("urn").toString(); }
void SoundCloud::restoreAndroidTrack(const QVariantMap &track, qint64 position) {
    if (!urn(track).startsWith("soundcloud:tracks:")) { set("restoreCleared", true); return; }
    if (!m_state.value("current").toMap().isEmpty() || m_playGeneration != 0) return;
    m_androidRestoreTrack = track;
    m_restorePosition = qMax<qint64>(0, position);
    m_androidRestorePending = true;
    tryRestoreAndroidTrack();
}
void SoundCloud::tryRestoreAndroidTrack() {
    if (!m_androidRestorePending) return;
    if (m_state.value("connected").toBool() && !m_state.value("signedIn").toBool()) {
        m_androidRestorePending = false; m_androidRestoreTrack.clear(); set("restoreCleared", true); return;
    }
    if (!m_restoreChecked && !QSettings().value("playback/session").toByteArray().isEmpty()) return;
    if (!m_state.value("signedIn").toBool()) return;
    if (!m_state.value("current").toMap().isEmpty() || m_playGeneration != 0) {
        m_androidRestorePending = false; m_androidRestoreTrack.clear(); set("restoreCleared", true); return;
    }
    const auto track = m_androidRestoreTrack;
    const auto position = m_restorePosition;
    m_androidRestorePending = false; m_androidRestoreTrack.clear();
    m_queue = {track}; m_queueIndex = 0; resetQueueOrder();
    set("queue", m_queue); set("queueIndex", m_queueIndex);
    startTrack(track, false, position);
}
void SoundCloud::failAndroidRestore() {
    if (!m_restoringPlayback) return;
    m_restoringPlayback = false;
    if (m_snapshotPlayback) return;
    set("restoreCleared", true); set("current", QVariantMap{});
    m_queue.clear(); m_queueIndex = -1; resetQueueOrder(); set("queue", m_queue); set("queueIndex", -1);
}
// UI values are seconds and UTC calendar days; API ranges are inclusive.
QVariantMap SoundCloud::validateTrackFilters(const QVariantMap &filters) const {
    QUrlQuery query;
    for (const auto &key : {QStringLiteral("genres"), QStringLiteral("tags")}) {
        QStringList values;
        for (const auto &value : filters.value(key).toString().split(','))
            if (!value.trimmed().isEmpty()) values.append(value.trimmed());
        if (!values.isEmpty()) query.addQueryItem(key, values.join(','));
    }
    for (const auto &key : {QStringLiteral("duration"), QStringLiteral("bpm")}) {
        qint64 bounds[2] = {}; bool present[2] = {};
        for (int i = 0; i < 2; ++i) {
            const auto name = key + (i ? "To" : "From");
            const auto value = filters.value(name).toString().trimmed();
            if (value.isEmpty()) continue;
            bool ok = false; bounds[i] = value.toLongLong(&ok); present[i] = true;
            const qint64 maximum = key == "duration" ? 2147483 : 2147483647;
            if (!ok || bounds[i] < 0 || bounds[i] > maximum || !QRegularExpression("^[0-9]+$").match(value).hasMatch())
                return {{"error", key == "duration" ? sangeTr("Длительность: укажите целые секунды от 0 до 2147483") : sangeTr("BPM: укажите целое число от 0 до 2147483647")}};
            query.addQueryItem(key + (i ? "[to]" : "[from]"), QString::number(bounds[i] * (key == "duration" ? 1000 : 1)));
        }
        if (present[0] && present[1] && bounds[0] > bounds[1]) return {{"error", sangeTr("Начало диапазона больше конца: ") + key}};
    }
    QDate dates[2];
    for (int i = 0; i < 2; ++i) {
        const auto value = filters.value(i ? "createdTo" : "createdFrom").toString().trimmed();
        if (value.isEmpty()) continue;
        dates[i] = QDate::fromString(value, "yyyy-MM-dd");
        if (!dates[i].isValid() || dates[i].toString("yyyy-MM-dd") != value) return {{"error", sangeTr("Дата загрузки: используйте ГГГГ-ММ-ДД")}};
        query.addQueryItem(i ? "created_at[to]" : "created_at[from]", value + (i ? " 23:59:59" : " 00:00:00"));
    }
    if (dates[0].isValid() && dates[1].isValid() && dates[0] > dates[1]) return {{"error", sangeTr("Начальная дата позже конечной")}};
    if (filters.value("fullOnly").toBool()) query.addQueryItem("access", "playable");
    return {{"query", query.query(QUrl::FullyEncoded)}};
}
bool SoundCloud::applyTrackFilters(const QVariantMap &filters) {
    const auto result = validateTrackFilters(filters);
    if (result.contains("error")) return false;
    m_trackFilters = QUrlQuery(result.value("query").toString());
    return true;
}
void SoundCloud::browse(const QString &page, const QString &query, bool force) {
    cancelCollectionSearch(); set("collectionSearchStatus", "");
    clearError(); QString path;
    const int profileGeneration = ++m_profileBrowseGeneration;
    set("collectionStatus", "loading");
    const bool personal = page == "likes" || page == "mine" || page == "playlists" || page == "history" || page == "feed" || page == "reposts" || page == "likedPlaylists" || page == "likedStations" || page == "repostedPlaylists";
    if (personal && !m_state.value("signedIn").toBool()) { ++m_listing; set("tracks", QVariantList{}); set("hasMore", false); set("heading", sangeTr("Войдите в SoundCloud")); set("collectionStatus", "unavailable"); m_nextHref.clear(); set("busy", false); return; }
    if (page == "likes") { path = "/me/likes/tracks"; set("heading", sangeTr("Любимые треки")); }
    else if (page == "likedPlaylists") { path = "/me/likes/playlists"; set("heading", sangeTr("Любимые плейлисты")); }
    else if (page == "likedStations") { path = "/me/likes/system-playlists"; set("heading", sangeTr("Любимые станции")); }
    else if (page == "repostedPlaylists") { path = "/me/reposts/playlists"; set("heading", sangeTr("Репосты плейлистов")); }
    else if (page == "reposts") { path = "/me/reposts/tracks"; set("heading", sangeTr("Репосты")); }
    else if (page == "mine") { path = "/me/tracks"; set("heading", sangeTr("Мои треки")); }
    else if (page == "playlists") { path = "/me/playlists"; set("heading", sangeTr("Мои плейлисты")); }
    else if (page == "userTracks" || page == "userSets" || page == "userLikes" || page == "userLikedPlaylists" || page == "userLikedStations" || page == "userReposts" || page == "userRepostedPlaylists") {
        if (!query.startsWith("soundcloud:users:") || query.mid(17).isEmpty()) {
            ++m_listing; m_nextHref.clear(); set("tracks", QVariantList{}); set("hasMore", false); set("busy", false); set("collectionStatus", "error"); fail(sangeTr("Некорректный профиль SoundCloud.")); return;
        }
        const auto userPath = apiPath("users", query);
        if (urn(m_state.value("visitedProfile").toMap()) != query)
            request(userPath, [this, query, profileGeneration](QJsonDocument doc) {
                if (profileGeneration == m_profileBrowseGeneration && urn(doc.object().toVariantMap()) == query) set("visitedProfile", doc.object().toVariantMap());
            }, "GET", {}, true, [this, profileGeneration](QString error) {
                if (profileGeneration == m_profileBrowseGeneration) fail(error);
            });
        const QHash<QString, QString> routes{{"userTracks", "/tracks"}, {"userSets", "/playlists"},
            {"userLikes", "/likes/tracks"}, {"userLikedPlaylists", "/likes/playlists"},
            {"userLikedStations", "/likes/system-playlists"}, {"userReposts", "/reposts/tracks"},
            {"userRepostedPlaylists", "/reposts/playlists"}};
        path = userPath + routes.value(page);
        set("heading", sangeTr("Публичная коллекция"));
    }
    else if (page == "history") { path = "/me/recently-played/tracks"; set("heading", sangeTr("Недавно слушали")); }
    else if (page == "feed") { path = "/me/feed/tracks"; set("heading", sangeTr("Лента подписок")); }
    else {
        if (query.trimmed().isEmpty() && (page != "tracks" || m_trackFilters.isEmpty())) { m_nextHref.clear(); ++m_listing; set("busy", false); set("tracks", QVariantList{}); set("hasMore", false); set("heading", sangeTr("Введите название или исполнителя")); return; }
        path = page == "users" ? "/users" : page == "sets" ? "/playlists" : "/tracks";
        QUrlQuery q = page == "tracks" ? m_trackFilters : QUrlQuery{}; if (!query.trimmed().isEmpty()) q.addQueryItem("q", query.trimmed()); path += "?" + q.query(QUrl::FullyEncoded); set("heading", sangeTr("Результаты: ") + query.trimmed());
    }
    if (page != "history") path += (path.contains('?') ? "&" : "?") + QString("limit=30&linked_partitioning=true");
    if (!force && path == m_lastPath && m_state.value("busy").toBool()) return;
    m_lastPath = path;
    if (!force && m_listings.contains(path)) {
        m_listingOrder.removeAll(path); m_listingOrder.append(path);
        ++m_listing; const auto cached = m_listings.value(path); m_nextHref = cached.next;
        set("collectionStatus", cached.tracks.isEmpty() ? "empty" : "ready");
        set("busy", false); set("tracks", cached.tracks); set("hasMore", !m_nextHref.isEmpty());
        if (page == "reposts") {
            QSet<QString> pending;
            for (const auto &entry : cached.tracks) if (!entry.toMap().value("user_favorite").toBool()) pending.insert(urn(entry.toMap()));
            if (!pending.isEmpty() && !m_likesComplete) syncLikes();
        }
        return;
    }
    collection(path);
}
// Pagination may return legacy numeric resource paths for URN-based requests.
// Compare their identity without manufacturing or requesting a new identifier.
static QString paginationResourcePath(const QUrl &url) {
    auto path = url.path(QUrl::FullyDecoded);
    path.replace(QRegularExpression("/soundcloud:(tracks|playlists|users):([0-9]+)(?=/|$)"), "/\\2");
    return path;
}
void SoundCloud::collection(const QString &path, bool append) {
    int generation = ++m_listing; set("collectionStatus", "loading"); set("busy", true); set("hasMore", false);
    if (!append) { m_collectionPages.clear(); m_nextHref.clear(); set("tracks", QVariantList{}); }
    QString requestPath = path;
    if (append && m_lastPath.startsWith("/tracks?")) {
        QUrl next(path); QUrlQuery query(next);
        const QUrlQuery original(QUrl(m_lastPath).query());
        for (const auto &item : original.queryItems()) {
            query.removeAllQueryItems(item.first);
            query.addQueryItem(item.first, item.second);
        }
        next.setQuery(query); requestPath = next.toString(QUrl::FullyEncoded);
    }
    request(requestPath, [this, generation, append, requestPath](QJsonDocument doc) {
        if (generation != m_listing) return;
        if (!doc.isArray() && !doc.object().value("collection").isArray()) {
            cancelCollectionSearch(); set("collectionSearchStatus", "error");
            set("collectionStatus", "error"); set("busy", false);
            set("hasMore", append && !m_nextHref.isEmpty()); fail(sangeTr("SoundCloud вернул неполный список. Повторите загрузку.")); return;
        }
        auto list = append ? m_state.value("tracks").toList() : QVariantList{};
        if (!append || m_collectionSeenGeneration != generation || m_collectionSeenSize != list.size()) {
            m_collectionSeen.clear();
            for (const auto &old : list) m_collectionSeen.insert(urn(old.toMap()));
        }
        m_collectionSeenGeneration = generation;
        auto &seen = m_collectionSeen;
        const int previousSize = list.size();
        QSet<QString> newLikes;
        for (auto item : items(doc)) {
            auto map = item.toMap();
            if (m_lastPath.startsWith("/me/likes/tracks")) {
                const auto id = urn(map);
                if (!m_likedTracks.contains(id)) newLikes.insert(id);
                m_likedTracks.insert(id); map["user_favorite"] = true;
            }
            const auto id = urn(map);
            const bool playlistRows = m_lastPath.startsWith("/playlists/") && QUrl(m_lastPath).path().endsWith("/tracks");
            if (!playlistRows && seen.contains(id)) continue;
            seen.insert(id);
            list.append(map);
        }
        m_collectionPages.insert(requestPath);
        set("collectionStatus", list.isEmpty() ? "empty" : "ready");
        {
            const QScopedValueRollback offset(m_collectionAppendOffset, append ? previousSize : -1);
            set("tracks", list);
        }
        m_collectionSeenSize = list.size();
        const auto next = doc.object().value("next_href").toString();
        const QUrl nextUrl(next);
        const bool invalidNext = !next.isEmpty() && (next == m_nextHref || m_collectionPages.contains(next)
            || nextUrl.scheme() != "https" || nextUrl.host() != "api.soundcloud.com" || !nextUrl.userInfo().isEmpty()
            || (nextUrl.port() != -1 && nextUrl.port() != 443) || paginationResourcePath(nextUrl) != paginationResourcePath(QUrl(requestPath.startsWith('/') ? "https://api.soundcloud.com" + requestPath : requestPath)));
        m_nextHref = invalidNext ? QString{} : next;
        if (invalidNext) { cancelCollectionSearch(); set("collectionSearchStatus", "error"); }
        set("hasMore", !m_nextHref.isEmpty()); set("busy", false);
        if (m_listings.size() >= 8 && !m_listings.contains(m_lastPath)) {
            QString victim;
            for (const auto &key : m_listingOrder)
                if (m_listings.contains(key)) { victim = key; break; }
            m_listings.remove(victim.isEmpty() ? m_listings.begin().key() : victim);
        }
        m_listingOrder.erase(std::remove_if(m_listingOrder.begin(), m_listingOrder.end(),
            [this](const QString &key) { return !m_listings.contains(key); }), m_listingOrder.end());
        m_listingOrder.removeAll(m_lastPath); m_listingOrder.append(m_lastPath);
        auto &cached = m_listings[m_lastPath];
        if (!append) { cached.positions.clear(); cached.indexedCount = 0; }
        cached.tracks = m_state.value("tracks").toList(); cached.next = m_nextHref;
        if (m_collectionSearch && !m_searchPlaylist) {
            if (m_nextHref.isEmpty()) { cancelCollectionSearch(); set("collectionSearchStatus", "complete"); }
            else if (--m_searchPagesRemaining <= 0) { cancelCollectionSearch(); set("collectionSearchStatus", "limit"); }
            else QTimer::singleShot(350, this, [this, generation] { if (m_collectionSearch && !m_searchPlaylist && generation == m_listing) more(); });
        }
        if (m_state.value("hidePreviewTracks").toBool() && collectionTracks().isEmpty() && !m_nextHref.isEmpty())
            QTimer::singleShot(350, this, [this, generation] { if (generation == m_listing) more(); });
        if (!newLikes.isEmpty()) refreshLikeStates(newLikes);
        if (m_lastPath.startsWith("/me/reposts/tracks")) {
            QSet<QString> pending;
            for (const auto &entry : list) if (!entry.toMap().value("user_favorite").toBool()) pending.insert(urn(entry.toMap()));
            if (!pending.isEmpty() && !m_likesComplete) syncLikes();
        }
    }, "GET", {}, true, [this, generation, append](QString error) {
        if (generation != m_listing) return;
        cancelCollectionSearch(); set("collectionSearchStatus", "error");
        const bool unavailable = error.contains(sangeTr("не нашёл этот ресурс")) || error.contains(sangeTr("ограничил доступ"));
        set("collectionStatus", unavailable ? "unavailable" : "error");
        set("hasMore", append && !m_nextHref.isEmpty()); set("busy", false); fail(error);
    });
}
void SoundCloud::relatedSources(const QVariantList &sources, std::function<bool()> current, Callback done, TokenFailure failed) {
    const auto selected = Recommendations::seeds(sources);
    if (selected.isEmpty()) { done(QJsonDocument(QJsonArray{})); return; }
    struct Batch { QList<QVariantList> results; int remaining; QString error; };
    auto batch = std::make_shared<Batch>();
    batch->results.resize(selected.size()); batch->remaining = selected.size();
    auto finish = [batch, current, done, failed] {
        if (!current() || --batch->remaining) return;
        QVariantList pool;
        // Round-robin sources; completion order must not affect ranking.
        for (int row = 0; row < 40; ++row)
            for (const auto &list : std::as_const(batch->results)) if (row < list.size()) pool.append(list[row]);
        if (pool.isEmpty() && !batch->error.isEmpty()) { failed(batch->error); return; }
        done(QJsonDocument(QJsonArray::fromVariantList(pool)));
    };
    for (int i = 0; i < selected.size(); ++i) {
        const auto seed = selected[i].toMap();
        request(apiPath("tracks", urn(seed)) + "/related?limit=40&linked_partitioning=true",
            [batch, i, seed, current, finish](QJsonDocument doc) {
                if (!current()) return;
                auto tracks = items(doc).mid(0, 40);
                for (auto &entry : tracks) {
                    auto track = entry.toMap();
                    track["recommendationSource"] = seed.value("title");
                    track["recommendationSourceUrn"] = urn(seed);
                    track["recommendationSourceAccount"] = Recommendations::artist(seed); entry = track;
                }
                batch->results[i] = tracks; finish();
            }, "GET", {}, true, [batch, current, finish](QString error) {
                if (!current()) return;
                batch->error = error; finish();
            }, {}, 0, true);
    }
}

void SoundCloud::loadHome(bool force) {
    if (!m_state.value("signedIn").toBool() || m_state.value("homeBusy").toBool()) return;
    if (!force && m_homeLoaded) return;
    if (force) m_firstLikes = {};
    const int generation = ++m_homeGeneration;
    set("homeBusy", true); set("homeError", ""); set("home", QVariantList{});
    // Независимые источники: недоступность одного не скрывает остальные.
    auto remaining = std::make_shared<int>(3);
    auto finish = [this, generation, remaining] {
        if (generation == m_homeGeneration && --*remaining == 0) {
            m_homeLoaded = m_state.value("homeError").toString().isEmpty(); set("homeBusy", false);
        }
    };
    auto failed = [this, generation, finish](QString error) {
        if (generation != m_homeGeneration) return;
        set("homeError", error); finish();
    };
    auto add = [this, generation](QString title, QString subtitle, QVariantList tracks, bool mix, int order, bool recommendations = false) {
        if (generation != m_homeGeneration) return;
        if (recommendations) {
            tracks = filterRecommendations(tracks);
            for (auto &entry : tracks) { auto track = entry.toMap(); track["scripAutomaticRecommendation"] = true; entry = track; }
        }
        QVariantList clean;
        QSet<QString> seen;
        for (const auto &track : tracks) {
            auto id = urn(track.toMap());
            if (!id.startsWith("soundcloud:tracks:") || seen.contains(id)) continue;
            seen.insert(id); clean.append(track);
        }
        if (clean.isEmpty()) return;
        auto shelves = m_state.value("home").toList();
        shelves.append(QVariantMap{{"title", title}, {"subtitle", subtitle}, {"tracks", clean}, {"mix", mix}, {"order", order}, {"recommendations", recommendations}});
        std::stable_sort(shelves.begin(), shelves.end(), [](const QVariant &a, const QVariant &b) { return a.toMap().value("order").toInt() < b.toMap().value("order").toInt(); });
        set("home", shelves);
    };
    request("/me/followings/tracks?limit=24", [add, finish](QJsonDocument doc) {
        auto tracks = items(doc);
        std::stable_sort(tracks.begin(), tracks.end(), [](const QVariant &a, const QVariant &b) { return a.toMap().value("created_at").toString() > b.toMap().value("created_at").toString(); });
        add(sangeTr("Новые релизы"), sangeTr("Свежие загрузки исполнителей из ваших подписок"), tracks, false, 1); finish();
    }, "GET", {}, true, failed);
    request("/me/recently-played/tracks", [add, finish](QJsonDocument doc) {
        add(sangeTr("Слушать снова"), sangeTr("Ваши недавние прослушивания"), items(doc), false, 3); finish();
    }, "GET", {}, true, failed);
    readLikes([this, generation, add, finish, failed](QJsonDocument doc) {
        if (generation != m_homeGeneration) return;
        auto tracks = items(doc).mid(0, 24);
        for (auto &entry : tracks) { auto track = entry.toMap(); track["user_favorite"] = true; entry = track; }
        add(sangeTr("Микс любимых"), sangeTr("Подборка Sange из последних добавленных любимых треков"), tracks, true, 0);
        if (tracks.isEmpty()) { finish(); return; }
        QSet<QString> excluded;
        for (const auto &track : items(doc)) excluded.insert(urn(track.toMap()));
        relatedSources(items(doc), [this, generation] { return generation == m_homeGeneration; },
            [this, add, finish, excluded](QJsonDocument related) {
                const auto ordered = Recommendations::select(filterRecommendations(items(related)), 48, excluded);
                QVariantList suggestions, discoveries;
                QHash<QString, int> suggestionArtists, discoveryArtists;
                for (const auto &track : ordered) {
                    const auto artist = Recommendations::artist(track);
                    const bool suggest = suggestions.size() < discoveries.size()
                        || (suggestions.size() == discoveries.size()
                            && suggestionArtists.value(artist) <= discoveryArtists.value(artist));
                    (suggest ? suggestions : discoveries).append(track);
                    ++(suggest ? suggestionArtists : discoveryArtists)[artist];
                }
                suggestions = Recommendations::select(suggestions, 24);
                discoveries = Recommendations::select(discoveries, 24);
                const auto explanation = [](const QVariantList &list) {
                    QSet<QString> sources;
                    for (const auto &entry : list) sources.insert(entry.toMap().value("recommendationSourceUrn").toString());
                    if (sources.size() > 1) return QString(sangeTr("По нескольким любимым трекам · SoundCloud"));
                    const auto title = list.isEmpty() ? QString{} : list.first().toMap().value("recommendationSource").toString();
                    return title.isEmpty() ? QString(sangeTr("По похожим трекам · SoundCloud")) : sangeTr("Похоже на «") + title + "» · SoundCloud";
                };
                add(sangeTr("Вам может понравиться"), explanation(suggestions), suggestions, false, 2, true);
                add(sangeTr("Микс открытий"), explanation(discoveries), discoveries, true, 0, true); finish();
            }, failed);
    }, failed);
    QTimer::singleShot(60000, this, [this, generation] {
        if (generation == m_homeGeneration && m_state.value("homeBusy").toBool()) {
            ++m_homeGeneration; set("homeBusy", false); set("homeError", sangeTr("Загрузка заняла слишком много времени. Обновите главную."));
        }
    });
}
void SoundCloud::restoreWaveState(const QVariantMap &snapshot) {
    m_progressStore.flush();
    const QString mode = snapshot.value("waveMode").toString();
    if (mode != "library" && mode != "discovery") return;
    m_familiarTracks = snapshot.value("waveFamiliar").toList().mid(0, 200);
    m_waveCandidates = snapshot.value("waveCandidates").toList().mid(0, 120);
    m_waveMode = mode; m_waveNext = snapshot.value("waveNext").toString();
    m_waveSeeds = snapshot.value("waveSeeds").toList().mid(0, 200);
    const bool legacyDiscovery = mode == "discovery" && snapshot.value("waveSourcePolicy").toInt() != 1;
    if (legacyDiscovery) {
        const auto trusted = filterRecommendations(m_familiarTracks);
        if (!trusted.isEmpty()) {
            m_waveSeeds = trusted;
        } else {
            erase_if(m_waveSeeds, [this](const QVariant &entry) {
                return recommendationExcluded(entry) || entry.toMap().value("scripAutomaticRecommendation").toBool();
            });
        }
    }
    m_waveRelatedNext = mode == "library" || snapshot.value("waveSourcePolicy").toInt() == 1
        ? snapshot.value("waveRelatedNext").toString() : QString{};
    m_waveLoadSeeds = snapshot.value("waveLoadSeeds").toBool();
    m_waveRetryAttempts = 0;
    m_waveSeedIndex = legacyDiscovery ? 0 : qBound(0, snapshot.value("waveSeedIndex").toInt(), 1000000);
    m_waveSeen.clear();
    if (mode == "library")
        for (const auto &id : snapshot.value("waveSeen").toStringList()) m_waveSeen.insert(id);
    set("waveMode", mode);
}
void SoundCloud::stopWave() {
    if (!m_waveMode.isEmpty()) savePlayback();
    ++m_waveGeneration;
    m_waveRetryTimer.stop();
    m_waveMode.clear(); m_waveWaiting = false; m_wavePreferenceWaiting = false;
    set("waveMode", ""); set("waveBusy", false); set("waveError", "");
}
void SoundCloud::startWave(const QString &mode) {
    if (!signedIn() || (mode != "library" && mode != "discovery")) return;
    if (mode == m_waveMode) { togglePlayback(); return; }
    stopPlayback();
    const auto saved = QJsonDocument::fromJson(QSettings().value("playback/waves/" + mode).toByteArray()).object().toVariantMap();
    const auto queue = saved.value("queue").toList();
    const int index = saved.value("index", -1).toInt();
    const bool valid = saved.value("account").toString() == urn(m_state.value("profile").toMap())
        && saved.value("waveMode").toString() == mode && index >= 0 && index < queue.size() && queue.size() <= 500
        && std::all_of(queue.begin(), queue.end(), [](const QVariant &t) { return urn(t.toMap()).startsWith("soundcloud:tracks:"); });
    if (valid) {
        m_queue = queue; m_queueIndex = index; resetQueueOrder();
        restoreWaveState(saved);
        m_waveWaiting = false; m_waveEmptyPages = 0;
        pruneRecommendations(false);
        set("queue", m_queue); set("queueIndex", index);
        startTrack(queue[index].toMap(), true, wavePosition(saved, mode));
        return;
    }
    m_familiarTracks.clear(); m_waveCandidates.clear();
    m_waveMode = mode; m_waveNext.clear(); m_waveSeeds.clear(); m_waveSeen.clear();
    m_waveRelatedNext.clear(); m_waveLoadSeeds = false; m_waveRetryAttempts = 0;
    m_waveSeedIndex = 0; m_waveEmptyPages = 0; m_waveWaiting = true;
    m_queue.clear(); m_queueIndex = -1; resetQueueOrder();
    set("queue", m_queue); set("queueIndex", -1); set("waveMode", mode);
    setRepeat(false); setShuffle(false);
    set("playbackActive", true);
    refillWave();
}
void SoundCloud::chooseWavePreference(int value) {
    if (!signedIn() || m_recommendationAccount.isEmpty() || value < 0 || value > 2) return;
    setRecommendationPreference(value);
    ++m_waveGeneration;
    m_waveRetryTimer.stop(); m_waveRetryAttempts = 0; m_waveEmptyPages = 0;
    m_waveWaiting = false; m_wavePreferenceWaiting = false;
    set("waveBusy", false); set("waveError", "");
    if (m_crossfadeStarted) finishCrossfade(false);
    cancelPreload();
    syncQueueOrder();
    QVariantList candidates = m_waveCandidates;
    // Reconsider only unplayed automatic entries. Explicit additions keep their IDs and order.
    for (int i = m_queue.size() - 1; i > m_queueIndex; --i) {
        if (!m_queue[i].toMap().value("scripAutomaticRecommendation").toBool()) continue;
        candidates.prepend(m_queue[i]);
        m_queue.removeAt(i); m_queueIds.removeAt(i);
    }
    if (m_familiarTracks.isEmpty()) m_familiarTracks = items(m_firstLikes).mid(0, 200);
    if (m_waveMode != "discovery") {
        m_waveNext.clear(); m_waveRelatedNext.clear(); m_waveLoadSeeds = false;
        m_waveSeeds = filterRecommendations(m_familiarTracks);
        if (m_waveSeeds.isEmpty() && m_queueIndex >= 0 && m_queueIndex < m_queue.size()
            && !m_queue[m_queueIndex].toMap().value("scripAutomaticRecommendation").toBool()
            && !recommendationExcluded(m_queue[m_queueIndex]))
            m_waveSeeds = {m_queue[m_queueIndex]};
        m_waveSeedIndex = 0;
    }
    m_waveMode = "discovery"; set("waveMode", m_waveMode);
    const auto selected = Recommendations::mix(rankWaveTracks(m_familiarTracks),
        rankWaveTracks(candidates), value, 8, waveCooldown(24));
    int first = -1;
    for (const auto &entry : selected) {
        auto track = entry.toMap(); track["scripAutomaticRecommendation"] = true;
        const int at = first < 0 ? m_queueIndex + 1 : m_queue.size();
        if (first < 0) first = at;
        m_queue.insert(at, track); m_queueIds.insert(at, m_nextQueueId++);
    }
    m_plannedId = -1; m_forceNext = false;
    set("queue", m_queue);
    if (first >= 0) {
        playQueue(first);
    } else {
        // Keep the current audio until an eligible replacement arrives. Do not consume a manual entry.
        m_wavePreferenceWaiting = true;
        set("playbackActive", true); savePlayback(); refillWave();
    }
}
void SoundCloud::retryWave() {
    if (m_waveMode.isEmpty()) return;
    m_waveEmptyPages = 0; m_waveRetryAttempts = 0;
    if (m_waveRetryTimer.isActive()) { m_waveRetryTimer.stop(); set("waveBusy", false); }
    if (m_queueIndex + 1 >= m_queue.size()) { m_waveWaiting = true; set("playbackActive", true); }
    refillWave();
}
void SoundCloud::scheduleWaveRefill() {
    if (m_waveRetryAttempts >= 3) { set("waveBusy", false); set("waveError", sangeTr("Не удалось загрузить рекомендации. Повторите позже.")); return; }
    if (m_waveMode != "discovery" || (!m_waveWaiting && !m_state.value("playbackActive").toBool())) return;
    // Retry quietly without hammering an exhausted graph or an unavailable service.
    const auto delay = qMax(qint64(qMin(60000, 3000 * (1 << qMin(m_waveRetryAttempts, 5)))),
                            m_rateUntil.value("api") - m_requestNow());
    m_waveRetryAttempts = qMin(m_waveRetryAttempts + 1, 5);
    m_waveEmptyPages = 0;
    set("waveError", ""); set("waveBusy", true);
    m_waveRetryTimer.start(int(qMin(delay, qint64(std::numeric_limits<int>::max()))));
    savePlayback();
}
bool SoundCloud::appendWaveTracks(const QVariantList &tracks) {
    int firstAdded = m_queue.size();
    for (const auto &entry : tracks) {
        const auto id = Recommendations::id(entry);
        if (!Recommendations::playable(entry)) continue;
        if (m_waveMode == "library") {
            if (m_waveSeen.contains(id)) continue;
            m_waveSeen.insert(id); m_queue.append(entry);
        } else {
            auto track = entry.toMap();
            track["scripAutomaticRecommendation"] = true;
            m_queue.append(track);
        }
    }
    if (m_waveMode == "library" && m_waveNext.isEmpty()) m_waveSeen.clear();
    if (m_queue.size() == firstAdded) return false;
    m_waveEmptyPages = 0; m_waveRetryAttempts = 0;
    if (m_queueIndex > 40) {
        const int remove = m_queueIndex - 24;
        firstAdded -= remove;
        syncQueueOrder(); m_queueIds = m_queueIds.mid(remove);
        m_queue = m_queue.mid(remove); m_queueIndex -= remove;
        ++m_preloadGeneration; m_preloadIndex = -1; m_preloadUrn.clear();
        set("queueIndex", m_queueIndex);
    }
    set("queue", m_queue);
    if (m_wavePreferenceWaiting) {
        const int target = m_queueIndex + 1;
        syncQueueOrder();
        m_queue.move(firstAdded, target); m_queueIds.move(firstAdded, target);
        set("queue", m_queue); playQueue(target);
    } else if (m_waveWaiting) {
        playQueue(m_queueIndex + 1);
    } else {
        savePlayback(); prepareNext();
    }
    return true;
}

bool SoundCloud::refillWaveFromReserve() {
    if ((!m_waveWaiting && !m_wavePreferenceWaiting && !m_state.value("playbackActive").toBool()) ||
        m_queue.size() - m_queueIndex > 5) return false;
    const auto known = rankWaveTracks(m_familiarTracks);
    const auto fresh = rankWaveTracks(m_waveCandidates);
    for (const int distance : {24, 12, 6, 3, 1}) {
        if (distance < 24 && m_queueIndex + 1 < m_queue.size() && !m_wavePreferenceWaiting) break;
        const auto excluded = waveCooldown(distance);
        auto selected = Recommendations::mix(known, fresh, m_recommendationPreference, 8, excluded);
        if (selected.isEmpty()) selected = Recommendations::select(known, 8, excluded);
        if (appendWaveTracks(selected)) return true;
    }
    return false;
}

void SoundCloud::refillWave() {
    if (m_waveMode.isEmpty() || m_state.value("waveBusy").toBool()) return;
    const int generation = m_waveGeneration;
    if (m_waveMode == "discovery") {
        const auto usable = [this](const QVariant &seed) {
            const auto id = Recommendations::id(seed);
            return !recommendationExcluded(seed) && Recommendations::playable(seed)
                && m_likeOverrides.value(id, true);
        };
        if (erase_if(m_waveSeeds, [usable](const QVariant &seed) { return !usable(seed); })) {
            m_waveRelatedNext.clear(); m_waveSeedIndex = 0;
        }
        if (m_waveRelatedNext.isEmpty()) {
            QSet<QString> ids;
            for (const auto &seed : m_waveSeeds) ids.insert(Recommendations::id(seed));
            for (const auto &track : m_familiarTracks) {
                const auto id = Recommendations::id(track);
                if (ids.contains(id) || !track.toMap().value("user_favorite").toBool() || !usable(track)) continue;
                m_waveSeeds.prepend(track);
                if (m_waveSeeds.size() > 200) m_waveSeeds.removeLast();
                ids.insert(id);
                m_waveSeedIndex = 0;
            }
        }
    }
    const bool seeds = m_waveMode == "discovery" && (m_waveSeeds.isEmpty() || m_waveLoadSeeds ||
        (m_waveRelatedNext.isEmpty() && !m_waveNext.isEmpty() && !m_familiarTracks.isEmpty() && m_waveSeedIndex >= 12));
    QString path;
    if (m_waveMode == "library" || seeds)
        path = m_waveNext.isEmpty() ? QString("/me/likes/tracks?limit=50&linked_partitioning=true") : m_waveNext;
    else if (!m_waveRelatedNext.isEmpty()) path = m_waveRelatedNext;
    else {
        const auto seed = m_waveSeeds[m_waveSeedIndex++ % m_waveSeeds.size()].toMap();
        path = apiPath("tracks", urn(seed)) + "/related?limit=40&linked_partitioning=true";
    }
    set("waveBusy", true); set("waveError", "");
    const bool multiple = m_waveMode == "discovery" && !seeds && m_waveRelatedNext.isEmpty()
        && Recommendations::seeds(m_waveSeeds).size() > 1;
    auto received = [this, generation, seeds, path, multiple](QJsonDocument doc) {
        if (generation != m_waveGeneration) return;
        set("waveBusy", false);
        auto tracks = items(doc);
        if (m_waveMode == "discovery" && !seeds && !multiple && !m_waveSeeds.isEmpty()) {
            const auto seed = m_waveSeeds[(m_waveSeedIndex - 1 + m_waveSeeds.size()) % m_waveSeeds.size()].toMap();
            for (auto &entry : tracks) {
                auto track = entry.toMap(); track["recommendationSource"] = seed.value("title");
                track["recommendationSourceUrn"] = urn(seed);
                track["recommendationSourceAccount"] = Recommendations::artist(seed); entry = track;
            }
        }
        if (seeds) {
            m_waveLoadSeeds = false;
            m_waveSeedIndex = 0;
            m_familiarTracks = (m_familiarTracks + tracks).mid(0, 200);
            for (const auto &entry : tracks) {
                const auto id = urn(entry.toMap());
                if (Recommendations::playable(entry) && !recommendationExcluded(entry)
                    && std::none_of(m_waveSeeds.cbegin(), m_waveSeeds.cend(), [&id](const QVariant &seed) {
                        return Recommendations::id(seed) == id;
                    })) m_waveSeeds.append(entry);
            }
            m_waveNext = doc.object().value("next_href").toString();
            if (m_waveNext == path || m_waveSeeds.size() >= 200) m_waveNext.clear();
            m_waveSeeds = m_waveSeeds.mid(0, 200);
            if (!m_waveSeeds.isEmpty()) { refillWave(); return; }
        } else {
            if (m_waveMode == "discovery") {
                m_waveRelatedNext = doc.object().value("next_href").toString();
                if (m_waveRelatedNext == path) m_waveRelatedNext.clear();
            }
            if (m_waveMode == "library") m_waveNext = doc.object().value("next_href").toString();
            if (m_waveMode == "library") {
                if (m_waveNext.isEmpty() && tracks.isEmpty()) m_waveSeen.clear();
                for (int i = tracks.size() - 1; i > 0; --i)
                    tracks.swapItemsAt(i, QRandomGenerator::global()->bounded(i + 1));
            } else {
                // Keep playable candidates from several refills for sparse graphs and outages.
                QVariantList reserve;
                QSet<QString> ids;
                for (const auto &entry : tracks + m_waveCandidates) {
                    const auto id = Recommendations::id(entry);
                    if (!Recommendations::playable(entry) || recommendationExcluded(entry) || ids.contains(id)) continue;
                    ids.insert(id); reserve.append(entry);
                    if (reserve.size() == 120) break;
                }
                m_waveCandidates = reserve;
                tracks = Recommendations::mix(rankWaveTracks(m_familiarTracks), rankWaveTracks(tracks),
                    m_recommendationPreference, 8, waveCooldown(24));
            }
            if (appendWaveTracks(tracks)) return;
        }
        m_waveEmptyPages += multiple ? 3 : 1;
        if (m_waveEmptyPages < 6 && (!m_waveSeeds.isEmpty() || !m_waveNext.isEmpty())) { refillWave(); return; }
        if (m_waveMode == "discovery") {
            m_waveRelatedNext.clear();
            m_waveLoadSeeds = !m_waveNext.isEmpty();
            if (!m_waveLoadSeeds && refillWaveFromReserve()) return;
            scheduleWaveRefill();
        } else set("waveError", sangeTr("Добавьте любимые треки и попробуйте снова."));
    };
    auto failed = [this, generation](QString) {
        if (generation != m_waveGeneration) return;
        set("waveBusy", false);
        if (m_waveMode == "discovery") {
            if (!refillWaveFromReserve()) scheduleWaveRefill();
        }
        else set("waveError", sangeTr("Волна не загрузилась. Проверьте подключение и повторите."));
    };
    if (multiple) {
        auto rotated = m_waveSeeds;
        const int offset = (m_waveSeedIndex - 1 + rotated.size()) % rotated.size();
        std::rotate(rotated.begin(), rotated.begin() + offset, rotated.end());
        m_waveSeedIndex += 2;
        relatedSources(rotated, [this, generation] { return generation == m_waveGeneration; }, received, failed);
    } else request(path, received, "GET", {}, true, failed, {}, 0, true);
}

void SoundCloud::playMix(const QVariantList &tracks, int index) {
    if (tracks.isEmpty()) return;
    const int selectedIndex = qBound(0, index, int(tracks.size()) - 1);
    QVariantList queue;
    int selectedQueueIndex = -1;
    int previousQueueIndex = -1;
    int nextQueueIndex = -1;
    for (int i = 0; i < tracks.size(); ++i) {
        const auto &track = tracks[i];
        if (!urn(track.toMap()).startsWith("soundcloud:tracks:") || previewHidden(track.toMap())) continue;
        const int queueIndex = queue.size();
        queue.append(track);
        if (i < selectedIndex) previousQueueIndex = queueIndex;
        else if (i == selectedIndex) selectedQueueIndex = queueIndex;
        else if (nextQueueIndex < 0) nextQueueIndex = queueIndex;
    }
    if (queue.isEmpty()) return;
    stopWave();
    const int playIndex = selectedQueueIndex >= 0 ? selectedQueueIndex
        : nextQueueIndex >= 0 ? nextQueueIndex : previousQueueIndex;
    m_queue = queue; resetQueueOrder();
    set("queue", m_queue); playQueue(playIndex);
}
void SoundCloud::playStation(const QVariantMap &seed) {
    stopWave();
    if (!urn(seed).startsWith("soundcloud:tracks:")) return;
    const int generation = ++m_playGeneration;
    request(apiPath("tracks", urn(seed)) + "/related?limit=40", [this, generation, seed](QJsonDocument doc) {
        if (generation != m_playGeneration) return;
        QVariantList queue{seed};
        for (const auto &entry : items(doc))
            if (urn(entry.toMap()) != urn(seed)) queue.append(entry);
        playMix(queue);
    });
}

void SoundCloud::listDestinations(const QString &next) {
    if (!signedIn() || m_state.value("loadingDestinations").toBool()) return;
    if (!next.isEmpty() && next != m_state.value("destinationNext").toString()) return;
    if (next.isEmpty()) { set("destinations", QVariantList{}); set("destinationNext", ""); }
    const int generation = m_playlistOperationGeneration;
    set("loadingDestinations", true);
    request(next.isEmpty() ? QString("/me/playlists?limit=50&linked_partitioning=true") : next,
        [this, generation](QJsonDocument doc) {
            if (generation != m_playlistOperationGeneration) return;
            auto list = m_state.value("destinations").toList();
            list.append(items(doc));
            set("destinations", list);
            set("destinationNext", doc.object().value("next_href").toString());
            set("loadingDestinations", false);
        }, "GET", {}, true, [this, generation](QString error) {
            if (generation != m_playlistOperationGeneration) return;
            set("loadingDestinations", false); fail(error);
        });
}

void SoundCloud::saveToPlaylist(const QString &track, const QString &playlist, const QString &newTitle) {
    saveTracksToPlaylist({QVariantMap{{"urn", track}}}, playlist, newTitle, {});
}
void SoundCloud::saveTracksToPlaylist(const QVariantList &tracks, const QString &playlist,
                                    const QString &newTitle, const QString &token) {
    auto reject = [this, token](const QString &error) {
        if (token.isEmpty()) fail(error); else emit selectionSaved(token, false, error);
    };
    if (m_playlistWriteBusy) { reject(sangeTr("Дождитесь завершения записи плейлиста.")); return; }
    if (!signedIn() || tracks.isEmpty()) { reject(sangeTr("Войдите в SoundCloud и выберите треки.")); return; }
    if (playlist.isEmpty() ? newTitle.trimmed().isEmpty() || newTitle.trimmed().size() > 255
                           : !playlist.startsWith("soundcloud:playlists:")) {
        reject(sangeTr("Укажите плейлист или название длиной до 255 символов.")); return;
    }
    if (tracks.size() > 500) { reject(sangeTr("В плейлисте может быть не более 500 треков.")); return; }
    QJsonArray additions;
    for (const auto &value : tracks) {
        const auto id = urn(value.toMap());
        if (!id.startsWith("soundcloud:tracks:")) { reject(sangeTr("Выбор содержит недоступную запись.")); return; }
        additions.append(QJsonObject{{"urn", id}});
    }
    m_playlistWriteBusy = true;
    const int epoch = m_playlistOperationGeneration;
    set("savingTrack", true);
    auto failed = [this, epoch, reject](QString error) {
        if (epoch != m_playlistOperationGeneration) return;
        m_playlistWriteBusy = false; set("savingTrack", false); reject(error);
    };
    auto done = [this, epoch, token](QJsonDocument) {
        if (epoch != m_playlistOperationGeneration) return;
        m_playlistWriteBusy = false; set("savingTrack", false); invalidatePlaylists();
        if (token.isEmpty()) emit trackSaved(); else emit selectionSaved(token, true, {});
    };
    if (playlist.isEmpty()) {
        QJsonObject album{{"title", newTitle.trimmed()}, {"sharing", "private"},
                          {"set_type", token.isEmpty() ? "album" : "playlist"}, {"tracks", additions}};
        request("/playlists", done, "POST", {{"playlist", album}}, true, failed);
        return;
    }
    fetchPlaylistSnapshot(playlist, [=, this](QVariantMap original) {
        validatePlaylistSnapshot(playlist, original, [=, this](QVariantMap latest) {
            QJsonArray updated;
            bool present = false;
            for (const auto &value : latest.value("tracks").toList()) {
                const auto id = urn(value.toMap());
                present |= token.isEmpty() && id == additions.first().toObject().value("urn").toString();
                updated.append(QJsonObject{{"urn", id}});
            }
            if (present) { done({}); return; }
            if (updated.size() + additions.size() > 500) {
                failed(sangeTr("В плейлисте может быть не более 500 треков. Изменения не сохранены.")); return;
            }
            for (const auto &entry : additions) updated.append(entry);
            request(apiPath("playlists", playlist), done, "PUT", {{"playlist", QJsonObject{{"tracks", updated}}}}, true, failed);
        }, failed);
    }, failed);
}

void SoundCloud::cancelCollectionSearch() {
    m_collectionSearch = false;
    set("collectionSearching", false);
}
void SoundCloud::searchWholeCollection(bool playlist) {
    if (m_state.value(playlist ? "playlistBusy" : "busy").toBool() || (playlist ? m_playlistNext : m_nextHref).isEmpty()) return;
    m_searchPlaylist = playlist; m_searchPagesRemaining = 100;
    set("collectionSearchStatus", "loading");
    m_collectionSearch = true; set("collectionSearching", true);
    if (playlist) loadPlaylist(m_searchPlaylistItem, true); else more();
}
void SoundCloud::more() { if (!m_state.value("busy").toBool() && !m_nextHref.isEmpty()) collection(m_nextHref, true); }
void SoundCloud::loadPlaylist(const QVariantMap &item, bool append) {
    if (!append) { cancelCollectionSearch(); set("collectionSearchStatus", ""); m_searchPlaylistItem = item; m_playlistPages.clear(); }
    const auto id = urn(item);
    const auto previewType = item.value("preview_type").toString();
    const bool station = previewType == "station";
    const bool local = previewType == "mix";
    const bool system = id.startsWith("soundcloud:system-playlists:");
    if (!local && !(station ? id.startsWith("soundcloud:tracks:") : system || id.startsWith("soundcloud:playlists:"))) return;
    if (append && (m_state.value("playlistBusy").toBool() || m_playlistNext.isEmpty())) return;
    const int generation = ++m_playlistGeneration;
    const auto path = append ? m_playlistNext : station
        ? apiPath("tracks", id) + "/related?limit=40&linked_partitioning=true"
        : system ? apiPath("system-playlists", id) : apiPath("playlists", id) + "/tracks?limit=100&linked_partitioning=true";
    if (!append) {
        m_playlistNext.clear();
        set("playlistTracks", station ? QVariantList{item.value("seed").toMap()} : QVariantList{});
    }
    if (local) {
        set("playlistTracks", withLikeStates(item.value("tracks").toList()));
        set("playlistError", ""); set("playlistBusy", false); set("playlistHasMore", false);
        return;
    }
    set("playlistError", "");
    set("playlistBusy", true);
    set("playlistHasMore", false);
    request(path, [this, generation, append, path, station, system](QJsonDocument doc) {
        if (generation != m_playlistGeneration) return;
        if (!(system ? doc.object().value("tracks").isArray() : doc.isArray() || doc.object().value("collection").isArray())) {
            cancelCollectionSearch(); set("collectionSearchStatus", "error");
            set("playlistBusy", false); set("playlistHasMore", append && !m_playlistNext.isEmpty());
            set("playlistError", sangeTr("Не удалось загрузить список полностью. Повторите позже.")); return;
        }
        auto tracks = (append || station) ? m_state.value("playlistTracks").toList() : QVariantList{};
        QSet<QString> seen;
        for (const auto &track : tracks) seen.insert(urn(track.toMap()));
        for (const auto &track : system ? doc.object().value("tracks").toArray().toVariantList() : items(doc)) {
            const auto id = urn(track.toMap());
            if (!id.startsWith("soundcloud:tracks:") || ((station || system) && seen.contains(id))) continue;
            seen.insert(id); tracks.append(track);
        }
        const auto canonical = [](const QString &url) { return QUrl(url.startsWith('/') ? "https://api.soundcloud.com" + url : url).toString(); };
        m_playlistPages.insert(canonical(path));
        m_playlistNext = doc.object().value("next_href").toString();
        const QUrl next(m_playlistNext);
        const bool invalid = !m_playlistNext.isEmpty() && (m_playlistPages.contains(canonical(m_playlistNext))
            || next.scheme() != "https" || next.host() != "api.soundcloud.com" || !next.userInfo().isEmpty()
            || (next.port() != -1 && next.port() != 443) || paginationResourcePath(next) != paginationResourcePath(QUrl(canonical(path))));
        if (invalid) { m_playlistNext.clear(); cancelCollectionSearch(); set("collectionSearchStatus", "error"); }
        set("playlistTracks", withLikeStates(tracks));
        set("playlistHasMore", !m_playlistNext.isEmpty());
        set("playlistBusy", false);
        if (m_state.value("hidePreviewTracks").toBool() && playlistRows().isEmpty() && !m_playlistNext.isEmpty())
            QTimer::singleShot(350, this, [this, generation] { if (generation == m_playlistGeneration) loadPlaylist(m_searchPlaylistItem, true); });
        if (m_collectionSearch && m_searchPlaylist) {
            if (m_playlistNext.isEmpty()) { cancelCollectionSearch(); set("collectionSearchStatus", "complete"); }
            else if (--m_searchPagesRemaining <= 0) { cancelCollectionSearch(); set("collectionSearchStatus", "limit"); }
            else QTimer::singleShot(350, this, [this, generation] { if (m_collectionSearch && m_searchPlaylist && generation == m_playlistGeneration) loadPlaylist(m_searchPlaylistItem, true); });
        }
    }, "GET", {}, true, [this, generation](QString error) {
        if (generation != m_playlistGeneration) return;
        cancelCollectionSearch(); set("collectionSearchStatus", "error");
        set("playlistError", error);
        set("playlistHasMore", !m_playlistNext.isEmpty());
        set("playlistBusy", false);
    });
}
void SoundCloud::openPlaylist(const QVariantMap &item) {
    if (urn(item).isEmpty()) return;
    m_lastPath = apiPath("playlists", urn(item)) + "/tracks?linked_partitioning=true";
    set("heading", item.value("title")); collection(m_lastPath);
}
void SoundCloud::togglePlayback() {
    if (m_state.value("playbackActive").toBool()) pausePlayback(); else resumePlayback();
}
void SoundCloud::pausePlayback() {
    m_playbackRecoveryTimer.stop(); m_playbackRecovering = false;
    set("buffering", false);
    m_waveWaiting = false; m_wavePreferenceWaiting = false;
    if (m_waveRetryTimer.isActive()) { m_waveRetryTimer.stop(); set("waveBusy", false); }
    set("playbackActive", false);
    if (m_crossfadeStarted) { m_crossfade.pause(); m_preloadPlayer->pause(); }
    player().pause();
    savePlayback();
}
void SoundCloud::resumePlayback() {
    if (m_playbackRecovering) return;
    if (player().error() != QMediaPlayer::NoError && !m_state.value("current").toMap().isEmpty()) {
        startTrack(m_state.value("current").toMap(), true, m_state.value("position").toLongLong());
        return;
    }
    if (!m_waveMode.isEmpty() && (m_queueIndex < 0 || player().mediaStatus() == QMediaPlayer::EndOfMedia)) {
        set("playbackActive", true);
        if (m_queueIndex + 1 < m_queue.size()) playQueue(m_queueIndex + 1);
        else { m_waveWaiting = true; refillWave(); }
        return;
    }
    if (player().source().isEmpty()) {
        if (m_state.value("buffering").toBool()) {
            set("playbackActive", true);
        } else {
            auto track = m_state.value("current").toMap();
            if (track.isEmpty() && m_queueIndex >= 0 && m_queueIndex < m_queue.size())
                track = m_queue[m_queueIndex].toMap();
            if (!track.isEmpty()) startTrack(track, true, m_state.value("position").toLongLong());
        }
        return;
    }
    set("playbackActive", true);
    player().play();
    if (m_crossfadeStarted) { m_preloadPlayer->play(); m_crossfade.resume(); }
}
void SoundCloud::stopPlayback() {
    cancelSleepTimer();
    clearLoop();
    m_playbackRecoveryTimer.stop(); m_playbackRecovering = false;
    m_streamCache.suspend();
    cancelPreload();
    m_pendingSeek = -1;
    stopWave();
    m_androidRestorePending = false; m_androidRestoreTrack.clear(); m_restoringPlayback = false;
    ++m_playGeneration; ++m_preloadGeneration;
    m_startupPending = m_startupAudible = false;
    m_startupSourceSet = m_startupLoadedLogged = m_startupUsedPreload = m_preloadedRetryUsed = false;
    m_streamCandidates.clear(); m_streamCandidateIndex = -1; m_previewStreamAvailable = false;
    set("playbackActive", false);
    m_crossfade.stop(); m_crossfadeStarted = false;
    m_streamCache.interrupt(player().source());
    player().stop(); player().setSource(QUrl{});
    m_preloadPlayer->stop(); m_preloadPlayer->setSource(QUrl{});
    m_volumeFade.stop();
    updateOutputVolume(volumeLevel());
    m_preloadUrn.clear(); m_preloadIndex = -1;
    set("buffering", false); set("playing", false); set("current", QVariantMap{});
    set("position", 0); set("duration", 0);
    set("restoreCleared", true);
    savePlayback();
}
void SoundCloud::seek(qint64 position) {
    if (m_state.value("current").toMap().isEmpty() && player().source().isEmpty()) return;
    const qint64 duration = this->duration();
    const qint64 target = duration > 0 ? qBound(qint64(0), position, duration) : qMax(qint64(0), position);
    if (m_crossfadeStarted) finishCrossfade();
    if (m_loopEnd >= 0 && (target < m_loopStart || target >= m_loopEnd)) clearLoop();
    m_pendingSeek = target;
    set("position", target);
    applyPendingSeek();
}
void SoundCloud::applyPendingSeek() {
    if (m_playbackRecovering || m_pendingSeek < 0 || !player().isSeekable()) return;
    const auto status = player().mediaStatus();
    if (status == QMediaPlayer::NoMedia || status == QMediaPlayer::LoadingMedia || status == QMediaPlayer::InvalidMedia) return;
    const qint64 target = player().duration() > 0 ? qMin(m_pendingSeek, player().duration()) : m_pendingSeek;
    m_pendingSeek = -1;
    m_restorePosition = target;
    m_restoringPlayback = false;
    m_playerEffects.clear(); m_spareEffects.clear();
    {
        const QScopedValueRollback applyingSeek(m_applyingSeek, true);
        player().setPosition(target);
    }
    if (m_sleepAtEnd && m_sleepFade && player().duration() > 0) {
        m_sleepGain = qBound(0.0, (player().duration() - target) / 10000.0, 1.0);
        updateOutputVolume(volumeLevel());
    }
    set("position", player().position());
    if (m_state.value("playbackActive").toBool()) player().play();
    savePlaybackPosition();
    emit playbackSeeked();
}
QList<QPair<QString, QUrl>> SoundCloud::fullStreams(const QJsonObject &object) const {
    QList<QPair<QString, QUrl>> result;
    const QStringList keys = m_state.value("playbackQuality").toInt() == 1
        ? QStringList{"hls_aac_96_url", "hls_mp3_128_url", "hls_aac_160_url"}
        : QStringList{"hls_aac_160_url", "hls_aac_96_url", "hls_mp3_128_url"};
    for (const auto &key : keys) {
        const QUrl url(object.value(key).toString());
        if (!url.isEmpty()) result.append({key, url});
    }
    return result;
}
bool SoundCloud::preloadAllowed() const {
    if (!m_state.value("preloadEnabled", true).toBool()) return false;
#ifdef Q_OS_ANDROID
    if (m_state.value("preloadWifiOnly").toBool()) {
        auto *info = QNetworkInformation::instance();
        return info && info->supports(QNetworkInformation::Feature::TransportMedium)
            && info->transportMedium() == QNetworkInformation::TransportMedium::WiFi;
    }
#endif
    return true;
}
void SoundCloud::cancelPreload() {
    ++m_preloadGeneration;
    if (m_preloadReply) { auto reply = m_preloadReply; m_preloadReply.clear(); reply->abort(); }
    const auto source = m_preloadPlayer->source();
    m_streamCache.interrupt(source);
    m_preloadPlayer->stop(); m_preloadPlayer->setSource({});
    if (source != player().source()) m_streamCache.discard(source);
    m_preloadUrn.clear(); m_preloadIndex = -1; m_preloadCandidates.clear();
}
void SoundCloud::updatePreloadPolicy() {
    if (m_crossfadeStarted) finishCrossfade(false);
    m_streamCache.setBackgroundEnabled(preloadAllowed());
    prepareNext(true);
    if (preloadAllowed() && m_state.value("playing").toBool()) m_streamCache.warm(player().source());
}
bool SoundCloud::canResumePlayback() const {
    return !m_state.value("current").toMap().isEmpty() || (m_queueIndex >= 0 && m_queueIndex < m_queue.size()) || !m_waveMode.isEmpty();
}
bool SoundCloud::canGoNext() const {
    if (!m_waveMode.isEmpty()) return true;
    if (m_queueIndex < 0 || m_queueIndex >= m_queue.size()) return false;
    if ((m_forceNext && m_queueIndex + 1 < m_queue.size()) || m_historyCursor + 1 < m_history.size()) return true;
    if (m_state.value("repeatMode").toInt() == 2) return true;
    if (!m_state.value("shuffle").toBool()) return m_queueIndex + 1 < m_queue.size();
    for (int i = 0; i < m_queueIds.size(); ++i)
        if (i != m_queueIndex && !m_visited.contains(m_queueIds[i])) return true;
    return false;
}
bool SoundCloud::canGoPrevious() const {
    return !m_state.value("current").toMap().isEmpty()
        && (position() > 3000 || (!m_waveMode.isEmpty() ? m_queueIndex > 0 : m_historyCursor > 0));
}

void SoundCloud::startTrack(const QVariantMap &track, bool autoplay, qint64 position, bool recovery) {
    const bool hidden = previewHidden(track);
    prunePreviewQueue();
    if (hidden) {
        if (m_queueIndex >= 0 && m_queueIndex < m_queue.size()) {
            startTrack(m_queue[m_queueIndex].toMap(), autoplay);
        } else if (!m_waveMode.isEmpty() && autoplay) {
            set("current", QVariantMap{}); set("buffering", false);
            m_waveWaiting = true; set("playbackActive", true); refillWave();
        } else {
            pausePlayback(); player().stop();
            set("current", QVariantMap{}); set("buffering", false); set("playing", false);
        }
        return;
    }
    if (!recovery) {
        clearLoop();
        if (m_sleepAtEnd) cancelSleepTimer();
    }
    recordQueueEntry();
    m_pendingSeek = -1;
    m_forceNext = false;
    if (position <= 0) m_snapshotPlayback = false;
    if (!urn(track).startsWith("soundcloud:tracks:")) return;
    m_playbackRecoveryTimer.stop(); m_playbackRecovering = false;
    m_playbackIdleSeconds = 0; m_watchdogPosition = -1;
    if (!recovery) { m_preloadedRetryUsed = false; m_playbackRetries = 0; }
    m_startupClock.start(); m_lastStartupMs = 0; m_startupPending = true; m_startupAudible = false;
    m_startupInitialPosition = qMax<qint64>(0, position);
    m_startupSourceSet = false; m_startupLoadedLogged = false; m_startupUsedPreload = false;
    m_streamCandidates.clear(); m_streamCandidateIndex = -1; m_previewStreamAvailable = false;
    m_androidRestorePending = false; m_androidRestoreTrack.clear();
    m_restoringPlayback = !autoplay || position > 0;
    m_restorePosition = qMax<qint64>(0, position);
    set("restoreCleared", false); set("playbackActive", autoplay);
    m_streamCache.suspend();
    clearError(); ++m_playGeneration; startupStage("selection");
    m_volumeFade.stop();
    if (m_crossfadeStarted) finishCrossfade(false);
    const bool prepared = urn(track) == m_preloadUrn && !m_preloadPlayer->source().isEmpty() && m_preloadPlayer->error() == QMediaPlayer::NoError;
    if (!prepared) cancelPreload();
    m_startupUsedPreload = prepared;
    if (prepared) {
        const auto status = m_preloadPlayer->mediaStatus();
        startupStage(status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia
            ? "preloaded_ready_switch" : "preloaded_loading_switch");
    }
    ++m_preloadGeneration;
    m_streamCache.interrupt(player().source());
    player().stop(); player().setSource(QUrl{});
    if (prepared) {
        startupStage("preloaded_source");
        std::swap(m_activePlayer, m_preloadPlayer);
        m_startupSourceSet = true;
    }
    updateOutputVolume(volumeLevel());
    m_preloadUrn.clear(); m_preloadIndex = -1;
    set("current", track); set("position", position); set("duration", track.value("duration")); set("buffering", true);
    savePlayback();
    set("playbackAccess", track.value("access").toString());
    if (track.value("access").toString() == "preview") { set("playbackActive", false); set("buffering", false); failAndroidRestore(); fail(sangeTr("Доступен только короткий фрагмент. Откройте трек на SoundCloud.")); return; }
    if (track.value("access").toString() == "blocked" || track.value("streamable") == false) { set("playbackActive", false); set("buffering", false); failAndroidRestore(); fail(sangeTr("Этот трек недоступен для воспроизведения через API.")); return; }
    if (prepared) {
        set("buffering", player().mediaStatus() != QMediaPlayer::BufferedMedia && player().mediaStatus() != QMediaPlayer::LoadedMedia);
        if (m_restoringPlayback && (player().mediaStatus() == QMediaPlayer::LoadedMedia || player().mediaStatus() == QMediaPlayer::BufferedMedia)) {
            if (m_restorePosition > 0) player().setPosition(player().duration() > 0 ? qMin(m_restorePosition, player().duration()) : m_restorePosition);
            m_restoringPlayback = false;
            set("position", player().position());
        } else if (player().position() > 0) player().setPosition(0);
        if (m_state.value("playbackActive").toBool() && !m_restoringPlayback) player().play();
        prepareNext(); return;
    }
    const int generation = m_playGeneration; set("buffering", true);
    startupStage("streams_token_wait");
    request(apiPath("tracks", urn(track)) + "/streams", [this, generation](QJsonDocument doc) {
        if (generation != m_playGeneration) return;
        startupStage("streams_response");
        const auto object = doc.object();
        m_previewStreamAvailable = !object.value("preview_mp3_128_url").toString().isEmpty();
        m_streamCandidates = fullStreams(object);
        if (m_streamCandidates.isEmpty()) {
            if (m_previewStreamAvailable && m_state.value("hidePreviewTracks").toBool()) {
                auto preview = m_state.value("current").toMap(); preview["access"] = "preview";
                m_previewOnlyTracks.insert(urn(preview));
                refreshLikeStates();
                if (m_queueIndex >= 0 && m_queueIndex < m_queue.size()) m_queue[m_queueIndex] = preview;
                startTrack(preview, m_state.value("playbackActive").toBool());
                return;
            }
            m_startupPending = false; set("playbackActive", false); set("buffering", false); failAndroidRestore();
            fail(m_previewStreamAvailable
                ? sangeTr("SoundCloud предоставил только короткий фрагмент трека. Полная версия сейчас недоступна.")
                : sangeTr("SoundCloud не предоставил доступный аудиопоток."));
            return;
        }
        nextStream(generation, "initial");
    }, "GET", {}, true, [this, generation](QString message) {
        if (generation != m_playGeneration) return;
        Q_UNUSED(message);
        startupStage("streams_error"); recoverPlayback();
    }, [this, generation] {
        if (generation == m_playGeneration) startupStage("streams_http_start");
    });
}
// Recovery probes never carry OAuth or signed media URLs. An HTTP response proves
// connectivity; repeated transport failures and outages exhaust a bounded budget.
void SoundCloud::recoverPlayback() {
    if (m_playbackRecovering) return;
    if (!m_state.value("playbackActive").toBool()) {
        m_startupPending = false; set("buffering", false); failAndroidRestore();
        return;
    }
    m_recoveryPosition = m_pendingSeek >= 0 ? m_pendingSeek :
        qMax(m_state.value("position").toLongLong(), m_restoringPlayback ? m_restorePosition : player().position());
    m_playbackRecovering = true;
    m_connectionFailures = 0;
    ++m_playGeneration; // Ignore requests belonging to the broken source.
    m_startupPending = false;
    if (m_crossfadeStarted) finishCrossfade(false);
    cancelPreload();
    m_streamCache.interrupt(player().source());
    player().stop();
    player().setSource(QUrl{});
    set("position", m_recoveryPosition);
    savePlaybackPosition();
    set("buffering", true);
    m_playbackRecoveryTimer.start(1500);
}
void SoundCloud::checkPlaybackConnection() {
    if (!m_playbackRecovering || !m_state.value("playbackActive").toBool()) return;
    const int generation = m_playGeneration;
    QNetworkRequest request(apiTransport(QUrl("https://api.soundcloud.com/")));
    request.setTransferTimeout(10000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    auto *reply = m_network->get(request);
    // Transfer timeout measures inactivity, so also bound the whole probe.
    QTimer::singleShot(10000, reply, [reply] { if (!reply->isFinished()) reply->abort(); });
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation] {
        reply->deleteLater();
        if (generation != m_playGeneration || !m_playbackRecovering ||
            !m_state.value("playbackActive").toBool()) return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 0 || status == 429 || status >= 500) {
            if (++m_connectionFailures >= 6) {
                pausePlayback();
                fail(status == 429 ? sangeTr("SoundCloud ограничил запросы. Повторите позже.")
                    : sangeTr("Не удалось восстановить связь с SoundCloud. Проверьте подключение и нажмите «Воспроизвести»."));
                return;
            }
            const int delay = 1500 * (1 << (m_connectionFailures - 1));
            m_playbackRecoveryTimer.start(status == 429 ? 60000 : delay);
            return;
        }
        m_playbackRecovering = false;
        if (++m_playbackRetries <= 2) {
            startTrack(m_state.value("current").toMap(), true, m_pendingSeek >= 0 ? m_pendingSeek : m_recoveryPosition, true);
            return;
        }
        skipFailedPlayback();
    });
}
void SoundCloud::skipFailedPlayback() {
    m_playbackRecoveryTimer.stop(); m_playbackRecovering = false;
    const auto id = urn(m_state.value("current").toMap());
    if (!m_failedPlaybackTracks.contains(id) && canGoNext()) {
        m_failedPlaybackTracks.insert(id);
        advancePlayback(false); // A broken track must not obey repeat-one.
    } else {
        pausePlayback();
        fail(sangeTr("Не удалось восстановить воспроизведение. Попробуйте другой трек или повторите позже."));
    }
}
void SoundCloud::startupStage(const char *stage) {
    if (!m_startupClock.isValid()) return;
    const qint64 elapsed = m_startupClock.elapsed();
    // Только номер попытки, этап и длительность: URL, OAuth и идентификатор трека исключены.
    qInfo().noquote() << "SCripStartup" << m_playGeneration << stage
                      << "delta_ms=" << elapsed - m_lastStartupMs << "total_ms=" << elapsed;
    m_lastStartupMs = elapsed;
}
void SoundCloud::nextStream(int generation, const char *reason) {
    if (generation != m_playGeneration) return;
    m_startupAudible = false;
    ++m_streamCandidateIndex;
    if (m_streamCandidateIndex >= m_streamCandidates.size()) {
        startupStage("streams_exhausted"); recoverPlayback();
        return;
    }
    qInfo().noquote() << "SCripStartup" << generation << "candidate=" << m_streamCandidates[m_streamCandidateIndex].first << "reason=" << reason;
    resolveStream(m_streamCandidates[m_streamCandidateIndex].second, generation);
}
void SoundCloud::resolveStream(const QUrl &url, int generation, int redirects) {
    if (generation != m_playGeneration) return;
    if (url.scheme() != "https" || url.host().isEmpty() || url.port(443) != 443 || redirects > 5 || !url.userInfo().isEmpty()) { startupStage("invalid_stream_address"); nextStream(generation, "invalid_address"); return; }
    // CDN SoundCloud выдаёт подписанные URL. OAuth передаём только API, никогда стороннему хосту.
    if (url.host() != "api.soundcloud.com") { startupStage("cdn_source"); m_startupSourceSet = true; player().setSource(m_streamCache.source(url)); if (m_state.value("playbackActive").toBool() && !m_restoringPlayback) player().play(); prepareNext(); return; }
    const auto wait = rateDeadline("streams") - m_requestNow();
    if (wait > 0) {
        deferRequest(wait, [=, this] { resolveStream(url, generation, redirects); });
        return;
    }
    QNetworkRequest req(apiTransport(url));
    req.setHeader(QNetworkRequest::UserAgentHeader, "Sange/" + QCoreApplication::applicationVersion());
    req.setPriority(QNetworkRequest::HighPriority); req.setRawHeader("Authorization", "OAuth " + m_access.toUtf8()); req.setTransferTimeout(20000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    auto *reply = m_network->get(req);
    connect(reply, &QNetworkReply::finished, this, [=, this] {
        reply->deleteLater(); if (generation != m_playGeneration) return;
        observeRate(reply, "streams");
        startupStage("stream_resolve_response");
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 429) { m_startupPending = false; set("playbackActive", false); set("buffering", false); failAndroidRestore(); fail(sangeTr("SoundCloud ограничил запросы. Повторите позже.")); return; }
        if (reply->error() != QNetworkReply::NoError || status >= 400) { nextStream(generation, "resolve_error"); return; }
        auto redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        if (!redirect.isEmpty()) { resolveStream(url.resolved(redirect), generation, redirects + 1); return; }
        auto doc = QJsonDocument::fromJson(reply->readAll());
        auto nextUrl = doc.object().value("url").toString();
        if (!nextUrl.isEmpty()) { resolveStream(QUrl(nextUrl), generation, redirects + 1); return; }
        nextStream(generation, "missing_url");
    });
}
void SoundCloud::loadFollowings() {
    if (!signedIn() || m_state.value("followingsReady").toBool() || m_state.value("followingsLoading").toBool()) return;
    m_followPages.clear();
    set("followings", QVariantMap{});
    set("followingsLoading", true);
    loadFollowingPage("/me/followings?limit=200&linked_partitioning=true");
}
void SoundCloud::loadFollowingPage(const QString &path) {
    if (m_followPages.contains(path)) {
        set("followingsLoading", false);
        fail(sangeTr("SoundCloud вернул повторную страницу подписок. Повторите попытку."));
        return;
    }
    m_followPages.insert(path);
    request(path, [this](QJsonDocument doc) {
        auto following = m_state.value("followings").toMap();
        for (const auto &entry : items(doc)) {
            const auto id = urn(entry.toMap());
            if (id.startsWith("soundcloud:users:")) following.insert(id, true);
        }
        set("followings", following);
        const auto next = doc.object().value("next_href").toString();
        if (!next.isEmpty()) { loadFollowingPage(next); return; }
        set("followingsReady", true);
        set("followingsLoading", false);
    }, "GET", {}, true, [this](QString message) {
        set("followingsLoading", false); fail(message);
    });
}
void SoundCloud::toggleFollow(const QVariantMap &user) {
    if (!signedIn()) { fail(sangeTr("Войдите в SoundCloud, чтобы подписаться на исполнителя.")); return; }
    const auto id = urn(user);
    if (!id.startsWith("soundcloud:users:") || id == urn(m_state.value("profile").toMap())) return;
    if (!m_state.value("followingsReady").toBool()) { loadFollowings(); return; }
    auto pending = m_state.value("followingPending").toMap();
    if (pending.value(id).toBool()) return;
    const bool followed = m_state.value("followings").toMap().value(id).toBool();
    pending.insert(id, true); set("followingPending", pending);
    request(apiPath("me/followings", id), [this, id, followed](QJsonDocument) {
        auto following = m_state.value("followings").toMap();
        following.insert(id, !followed); set("followings", following);
        auto pending = m_state.value("followingPending").toMap();
        pending.remove(id); set("followingPending", pending);
        auto profile = m_state.value("profile").toMap();
        profile["followings_count"] = qMax(0, profile.value("followings_count").toInt() + (followed ? -1 : 1));
        set("profile", profile);
        auto visited = m_state.value("visitedProfile").toMap();
        if (urn(visited) == id) {
            visited["followers_count"] = qMax(0, visited.value("followers_count").toInt() + (followed ? -1 : 1));
            set("visitedProfile", visited);
        }
        m_listings.remove("/me/feed/tracks?limit=30&linked_partitioning=true");
        m_homeLoaded = false;
    }, followed ? "DELETE" : "PUT", {}, true, [this, id](QString message) {
        auto pending = m_state.value("followingPending").toMap();
        pending.remove(id); set("followingPending", pending); fail(message);
    });
}
void SoundCloud::like(const QVariantMap &item) {
    if (urn(item).startsWith("soundcloud:playlists:") || urn(item).startsWith("soundcloud:system-playlists:")) { likeCollection(item); return; }
    if (!m_state.value("signedIn").toBool()) { fail(sangeTr("Войдите в аккаунт, чтобы менять избранное.")); return; }
    const auto id = urn(item); if (!id.startsWith("soundcloud:tracks:")) return; const bool liked = withLikeState(item).value("user_favorite").toBool();
    auto pending = m_state.value("likePending").toMap();
    if (pending.value(id).toBool()) return;
    pending[id] = true; set("likePending", pending);
    m_likeOverrides.insert(id, liked);
    const int generation = m_likeGeneration;
    ++m_likeRevision;
    request(apiPath("likes/tracks", id), [this, id, liked, generation, item](QJsonDocument) {
        if (generation != m_likeGeneration) return;
        auto pending = m_state.value("likePending").toMap(); pending.remove(id); set("likePending", pending);
        confirmEngagementCount(item, false, liked);
        m_likeOverrides.insert(id, !liked);
        if (liked) m_likedTracks.remove(id); else m_likedTracks.insert(id);
        if (m_waveMode == "discovery") {
            erase_if(m_familiarTracks, [&id](const QVariant &track) { return Recommendations::id(track) == id; });
            if (!liked && Recommendations::playable(item)) {
                auto seed = withLikeState(item);
                seed.remove("scripAutomaticRecommendation");
                seed.remove("recommendationSource");
                seed.remove("recommendationSourceUrn");
                seed.remove("recommendationSourceAccount");
                m_familiarTracks.prepend(seed);
                if (m_familiarTracks.size() > 200) m_familiarTracks.removeLast();
            }
        }
        refreshLikeStates({id});
        m_firstLikes = {};
        m_listings.remove("/me/likes/tracks?limit=30&linked_partitioning=true");
        savePlayback();
    }, liked ? "DELETE" : "POST", {}, true, [this, id, generation](QString message) {
        if (generation != m_likeGeneration) return;
        auto pending = m_state.value("likePending").toMap(); pending.remove(id); set("likePending", pending);
        refreshLikeStates({id}); fail(message);
    });
}
void SoundCloud::createPlaylist(const QString &title, bool includeCurrent) {
    if (!m_state.value("signedIn").toBool()) { fail(sangeTr("Сначала войдите в SoundCloud.")); return; }
    if (title.trimmed().isEmpty()) { fail(sangeTr("Укажите название плейлиста.")); return; }
    QJsonObject playlist{{"title", title.trimmed()}, {"sharing", "private"}};
    if (includeCurrent && !m_state.value("current").toMap().isEmpty()) playlist["tracks"] = QJsonArray{QJsonObject{{"urn", urn(m_state.value("current").toMap())}}};
    request("/playlists", [this](QJsonDocument) { browse("playlists", {}, true); }, "POST", {{"playlist", playlist}});
}
void SoundCloud::openExternal(const QString &value) {
    QUrl url(value);
    const bool soundcloud = url.host() == "soundcloud.com" || url.host().endsWith(".soundcloud.com");
    const bool updates = url.host() == "github.com" && (url.path() == "/sykia/sange/releases/latest" || url.path() == "/sosanii/sange/releases/latest");
    if (url.scheme() == "https" && (soundcloud || updates)) QDesktopServices::openUrl(url);
}
void SoundCloud::copyText(const QString &text) { QGuiApplication::clipboard()->setText(text); }

void SoundCloud::holdPreloadedAudio(QMediaPlayer *media) {
    if (media != m_preloadPlayer || m_crossfadeStarted || media->mediaStatus() != QMediaPlayer::BufferedMedia ||
        media->playbackState() != QMediaPlayer::PlayingState) return;
    media->pause();
    if (media->position() > 0) media->setPosition(0);
}

// Готовим только один следующий поток. Ошибки фоновой загрузки не прерывают текущий трек.
void SoundCloud::prepareNext(bool reset) {
    if (m_crossfadeStarted) return;
    if (!m_waveMode.isEmpty() && m_queue.size() - m_queueIndex < 6 && m_state.value("waveError").toString().isEmpty()) refillWave();
    bool allowed = preloadAllowed();
#ifdef Q_OS_ANDROID
    allowed = allowed && m_androidPreload;
    if (!allowed && m_startupPending) startupStage("preload_skipped");
#endif
    const bool ready = allowed && !(m_startupPending && !m_startupSourceSet)
        && m_queueIndex >= 0 && !m_queue.isEmpty() && !player().source().isEmpty();
    const int index = ready ? nextQueueIndex(true) : -1;
    const auto track = index >= 0 ? m_queue[index].toMap() : QVariantMap{};
    const bool playable = index >= 0 && track.value("access").toString() != "preview"
        && track.value("access").toString() != "blocked" && track.value("streamable") != false;
    if (!reset && playable && index == m_preloadIndex && urn(track) == m_preloadUrn
        && ((m_preloadReply && !m_preloadReply->isFinished())
            || (!m_preloadPlayer->source().isEmpty() && m_preloadPlayer->error() == QMediaPlayer::NoError))) return;
    cancelPreload();
    if (!playable) return;
    const int generation = m_preloadGeneration;
    m_preloadIndex = index; m_preloadUrn = urn(track);
    if (m_startupPending) startupStage("preload_request");
    request(apiPath("tracks", m_preloadUrn) + "/streams", [this, generation](QJsonDocument doc) {
        if (generation != m_preloadGeneration) return;
        const auto object = doc.object();
        for (const auto &candidate : fullStreams(object)) m_preloadCandidates.append(candidate.second);
        prepareStream(QUrl{}, generation);
    }, "GET", {}, true, [](QString) {}, {}, 0, true);
}
void SoundCloud::prepareStream(const QUrl &url, int generation, int redirects) {
    if (generation != m_preloadGeneration || !preloadAllowed()) return;
    if (url.scheme() != "https" || url.host().isEmpty() || url.port(443) != 443 || redirects > 5 || !url.userInfo().isEmpty()) {
        if (!m_preloadCandidates.isEmpty()) prepareStream(m_preloadCandidates.takeFirst(), generation);
        return;
    }
    if (url.host() != "api.soundcloud.com") {
        m_preloadPlayer->setSource(m_streamCache.source(url));
        // Подготавливаем источник без запуска декодирования и расхода батареи.
        return;
    }
    if (m_startupPending && !m_startupSourceSet) return;
    const auto wait = rateDeadline("streams") - m_requestNow();
    if (wait > 0) return;
    QNetworkRequest req(apiTransport(url));
    req.setHeader(QNetworkRequest::UserAgentHeader, "Sange/" + QCoreApplication::applicationVersion());
    req.setPriority(QNetworkRequest::LowPriority);
    req.setRawHeader("Authorization", "OAuth " + m_access.toUtf8());
    req.setTransferTimeout(20000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    auto *reply = m_network->get(req);
    m_preloadReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, url, generation, redirects] {
        reply->deleteLater();
        if (generation != m_preloadGeneration) return;
        observeRate(reply, "streams");
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 429) return;
        if (reply->error() != QNetworkReply::NoError) { prepareStream(QUrl{}, generation); return; }
        auto redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        if (!redirect.isEmpty()) { prepareStream(url.resolved(redirect), generation, redirects + 1); return; }
        const auto next = QJsonDocument::fromJson(reply->readAll()).object().value("url").toString();
        prepareStream(QUrl(next), generation, redirects + 1);
    });
}
