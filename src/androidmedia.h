#pragma once
#include <QObject>
#include <QPointer>
#include <QNetworkReply>
#include "artworkprocessor.h"
#include <QTimer>
#include <QNetworkAccessManager>
class SoundCloud;
class ArtworkNetworkFactory;

// Только Android: системная медиасессия использует тот же плеер и очередь.
class AndroidMedia : public QObject {
    Q_OBJECT
public:
    AndroidMedia(SoundCloud *soundcloud, ArtworkNetworkFactory *artwork, QObject *parent = nullptr);
    ~AndroidMedia() override;
    Q_INVOKABLE void setDarkTheme(bool dark);
private:
    void publish();
    SoundCloud *m_soundcloud;
    QNetworkAccessManager *m_network;
    QTimer m_timer;
    ArtworkProcessor m_artworkProcessor;
    QPointer<QNetworkReply> m_artworkReply;
    QString m_artworkUrl, m_artworkPath, m_lastState;
    bool m_playbackActive = false, m_publishPending = false;
};
