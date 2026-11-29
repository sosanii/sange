#include "trackmetadata.h"
#include "androidmedia.h"
#include "soundcloud.h"
#include "artworknetwork.h"
#include <QCoreApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QPointer>
#include <QStandardPaths>
#include <QSaveFile>
#include <QImage>
#include <QDir>
#include <QtCore/qcoreapplication_platform.h>

namespace {
QPointer<SoundCloud> controller;
void mediaAction(JNIEnv *, jclass, jint action, jlong position) {
    if (!qApp || QCoreApplication::closingDown()) return;
    QMetaObject::invokeMethod(qApp, [action, position] {
        if (!controller) return;
        switch (action) {
        case 0: controller->togglePlayback(); break;
        case 1: controller->previous(); break;
        case 2: controller->next(); break;
        case 3: controller->seek(position); break;
        case 4: controller->resumePlayback(); break;
        case 5: controller->pausePlayback(); break;
        case 6: controller->stopPlayback(); break;
        case 7: controller->like(controller->state().value("current").toMap()); break;
        case 8: controller->pausePlayback(); break; // Пауза из-за системного фокуса.
        }
    }, Qt::QueuedConnection);
}
void openAndroidLink(JNIEnv *, jclass, jstring value) {
    if (!qApp || QCoreApplication::closingDown() || !value) return;
    const auto link = QJniObject(value).toString();
    QMetaObject::invokeMethod(qApp, [link] { if (controller) controller->openLink(link); }, Qt::QueuedConnection);
}
void restoreTrack(JNIEnv *env, jclass, jstring json, jlong position) {
    if (!qApp || QCoreApplication::closingDown() || !json) return;
    const auto bytes = QJniObject(json).toString().toUtf8();
    const auto track = QJsonDocument::fromJson(bytes).object().toVariantMap();
    QMetaObject::invokeMethod(qApp, [track, position] {
        if (controller) controller->restoreAndroidTrack(track, position);
    }, Qt::QueuedConnection);
}
}
AndroidMedia::AndroidMedia(SoundCloud *soundcloud, ArtworkNetworkFactory *artwork, QObject *parent)
    : QObject(parent), m_soundcloud(soundcloud), m_network(artwork->create(this)) {
    controller = soundcloud;
    connect(&m_artworkProcessor, &ArtworkProcessor::ready, this, [this](const QString &path) {
        m_artworkPath = path; publish();
    });
    QJniEnvironment env;
    if (!env.registerNativeMethods("org/scrip/app/MediaBridge", {{"nativeAction", "(IJ)V", reinterpret_cast<void *>(mediaAction)},
        {"nativeRestore", "(Ljava/lang/String;J)V", reinterpret_cast<void *>(restoreTrack)}}))
        qWarning("Не удалось подключить системное управление музыкой");
    if (env.registerNativeMethods("org/scrip/app/SCripActivity", {{"nativeOpenLink", "(Ljava/lang/String;)V", reinterpret_cast<void *>(openAndroidLink)}}))
        QJniObject::callStaticMethod<void>("org/scrip/app/SCripActivity", "initializeLinks", "()V");
    QJniObject::callStaticMethod<void>("org/scrip/app/MediaBridge", "initialize", "(Landroid/content/Context;)V",
        QNativeInterface::QAndroidApplication::context().object());
    // Позиция обновляется не чаще раза в секунду; кнопки и смена трека — сразу.
    connect(soundcloud, &SoundCloud::catalogChanged, this, [this] {
        const auto s = m_soundcloud->playbackState();
        const bool active = s.value("playbackActive").toBool();
        if (active && !m_playbackActive)
            QJniObject::callStaticMethod<void>("org/scrip/app/MediaBridge", "preparePlayback", "()V");
        m_playbackActive = active;
        // Снимок после всей смены трека: промежуточный stop() не означает паузу.
        if (!m_publishPending) {
            m_publishPending = true;
            QTimer::singleShot(0, this, [this] { m_publishPending = false; publish(); });
        }
    });
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, &AndroidMedia::publish);

    // Перемотка, в том числе на паузе, не должна ждать секундного опроса.
    connect(soundcloud, &SoundCloud::playbackSeeked, this, &AndroidMedia::publish);
    publish();
}
AndroidMedia::~AndroidMedia() {
    QJniObject::callStaticMethod<void>("org/scrip/app/MediaBridge", "shutdown", "()V");
    controller.clear();
}
void AndroidMedia::publish() {
    const auto state = m_soundcloud->playbackState();
    if (state.value("playbackActive").toBool()) {
        if (!m_timer.isActive()) m_timer.start();
    } else {
        m_timer.stop();
    }
    const auto track = state.value("current").toMap();
    const auto user = track.value("user").toMap();
    QString artwork = track.value("artwork_url").toString();
    if (artwork.isEmpty()) artwork = user.value("avatar_url").toString();
    artwork.replace("-large.", "-t300x300.");
    if (artwork != m_artworkUrl) {
        m_artworkProcessor.cancel();
        if (m_artworkReply) { m_artworkReply->abort(); m_artworkReply = nullptr; }
        m_artworkUrl = artwork; m_artworkPath.clear();
        if (QUrl(artwork).scheme() == "https") {
            auto *reply = m_network->get(QNetworkRequest(QUrl(artwork)));
            m_artworkReply = reply;
            reply->setReadBufferSize(2 * 1024 * 1024 + 1);
            auto bytes = std::make_shared<QByteArray>();
            connect(reply, &QNetworkReply::readyRead, reply, [reply, bytes] {
                bytes->append(reply->read(2 * 1024 * 1024 + 1 - bytes->size()));
                if (bytes->size() > 2 * 1024 * 1024) reply->abort();
            });
            connect(reply, &QNetworkReply::finished, this, [this, reply, artwork, bytes] {
                reply->deleteLater();
                if (artwork != m_artworkUrl || reply->error() != QNetworkReply::NoError) return;
                bytes->append(reply->read(2 * 1024 * 1024 + 1 - bytes->size()));
                const QString path = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/widget/cover.png";
                m_artworkProcessor.process(*bytes, path);
            });
        }
    }
    const QJsonObject data{{"urn", track.value("urn").toString()}, {"title", track.value("title").toString()}, {"artist", TrackMetadata::displayArtist(track)},
        {"artwork", m_artworkPath}, {"artworkUrl", m_artworkUrl}, {"playing", state.value("playing").toBool()},
        {"buffering", state.value("buffering").toBool()},
        {"seekable", m_soundcloud->seekable()},
        {"liked", track.value("user_favorite").toBool()},
        {"active", state.value("playbackActive").toBool()}, {"hasTrack", !track.isEmpty()},
        {"position", state.value("position").toLongLong()}, {"duration", state.value("duration").toLongLong()},
        {"restoreCleared", state.value("restoreCleared").toBool()}};
    const auto json = QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
    if (json == m_lastState) return;
    m_lastState = json;
    QJniObject::callStaticMethod<void>("org/scrip/app/MediaBridge", "update", "(Ljava/lang/String;)V", QJniObject::fromString(json).object());
}

void AndroidMedia::setDarkTheme(bool dark) {
    const auto activity = QNativeInterface::QAndroidApplication::context();
    if (activity.isValid())
        activity.callMethod<void>("setDarkTheme", static_cast<jboolean>(dark));
}
