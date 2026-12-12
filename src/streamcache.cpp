#include "streamcache.h"
#include <QFile>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QDebug>
#include <QFileInfo>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QUuid>

namespace {
constexpr qint64 maximumObject = 8 * 1024 * 1024;
void respond(QTcpSocket *socket, int status, const QByteArray &body, const QByteArray &type = "application/octet-stream", const QByteArray &extra = {}, bool head = false, qint64 contentLength = -1) {
    if (!socket || socket->state() != QAbstractSocket::ConnectedState) return;
    socket->write("HTTP/1.1 " + QByteArray::number(status) + " OK\r\nConnection: close\r\nContent-Type: " + type + "\r\nContent-Length: " + QByteArray::number(contentLength >= 0 ? contentLength : body.size()) + "\r\n" + extra + "\r\n");
    if (!head) socket->write(body);
    socket->disconnectFromHost();
}
}
StreamCacheWorker::Entry::~Entry() { QFile::remove(file); }
StreamCacheWorker::StreamCacheWorker(QObject *parent) : QObject(parent) {
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &StreamCacheWorker::next);
    connect(&m_server, &QTcpServer::newConnection, this, &StreamCacheWorker::accept);
    m_server.listen(QHostAddress::LocalHost);
}
StreamCacheWorker::~StreamCacheWorker() {
    m_timer.stop();
    for (auto *reply : m_network.findChildren<QNetworkReply *>()) disconnect(reply, nullptr, this, nullptr);
    for (auto *socket : m_server.findChildren<QTcpSocket *>()) disconnect(socket, nullptr, this, nullptr);
}
QUrl StreamCacheWorker::map(const QUrl &remote, const QString &root, const QString &fallbackSuffix) {
    if ((remote.scheme() != "https" && !(remote.scheme() == "http" && remote.host() == "127.0.0.1")) || !remote.userInfo().isEmpty()) return remote;
    const QString identity = root + '\n' + remote.toString(QUrl::FullyEncoded);
    QString key = m_keys.value(identity);
    if (key.isEmpty()) {
        key = QUuid::createUuid().toString(QUuid::Id128);
        auto suffix = QFileInfo(remote.path()).suffix();
        if (suffix.isEmpty()) suffix = fallbackSuffix;
        if (QRegularExpression(QStringLiteral("^[a-zA-Z0-9]{1,8}$")).match(suffix).hasMatch()) key += '.' + suffix;
        m_keys.insert(identity, key);
        m_resources.insert(key, {remote, root});
    }
    QUrl local(QStringLiteral("http://127.0.0.1:%1/%2").arg(m_server.serverPort()).arg(key));
    return local;
}
QUrl StreamCacheWorker::source(const QUrl &remote) {
    if (!m_server.isListening() || !m_directory.isValid()) return remote;
    const QString root = remote.toString(QUrl::FullyEncoded);
    m_roots.removeAll(root); m_roots.append(root);
    // Текущий, следующий и недавно использованные источники сохраняют свои адреса.
    while (m_roots.size() > 4) {
        const QString expired = m_roots.takeFirst();
        m_children.remove(expired);
        for (auto it = m_resources.begin(); it != m_resources.end();) {
            if (it->root != expired) { ++it; continue; }
            m_keys.remove(expired + '\n' + it->remote.toString(QUrl::FullyEncoded));
            m_cache.remove(it.key()); it = m_resources.erase(it);
        }
    }
    return map(remote, root);
}
void StreamCacheWorker::suspend() {
    m_timer.stop(); m_root.clear(); m_pending.clear();
    if (m_background) {
        auto reply = m_background; m_background.clear();
        if (reply->property("demandWaiters").toInt() == 0) reply->abort();
        else reply->setProperty("cancelWhenIdle", true);
    }
}
void StreamCacheWorker::setBackgroundEnabled(bool enabled) {
    m_backgroundEnabled = enabled;
    if (!enabled) suspend();
}
// Release the decoder's loopback reads before a synchronous player stop/source
// reset. Its worker may otherwise wait for this thread to service the proxy.
// Keep resource mappings and completed cache entries available for resuming.
void StreamCacheWorker::interrupt(const QUrl &local) {
    const auto root = m_resources.value(local.path().mid(1)).root;
    if (root.isEmpty()) return;
    if (m_root == root) suspend();
    for (auto *socket : m_server.findChildren<QTcpSocket *>())
        if (socket->property("sourceRoot").toString() == root) socket->abort();
    for (auto *reply : m_network.findChildren<QNetworkReply *>())
        if (reply->property("sourceRoot").toString() == root && !reply->isFinished()) reply->abort();
}
void StreamCacheWorker::discard(const QUrl &local) {
    const auto root = m_resources.value(local.path().mid(1)).root;
    if (root.isEmpty()) return;
    interrupt(local);
    for (auto it = m_resources.begin(); it != m_resources.end();) {
        if (it->root != root) { ++it; continue; }
        m_keys.remove(root + '\n' + it->remote.toString(QUrl::FullyEncoded));
        m_cache.remove(it.key()); it = m_resources.erase(it);
    }
    m_children.remove(root); m_roots.removeAll(root);
}
void StreamCacheWorker::warm(const QUrl &local) {
    if (!m_backgroundEnabled) return;
    const auto resource = m_resources.value(local.path().mid(1));
    if (resource.root.isEmpty()) return;
    if (m_root == resource.root) return;
    suspend(); m_root = resource.root;
    m_pending = m_children.value(m_root);
    m_timer.start(2000); // Запуск и подготовка следующего трека получают фору.
}
QByteArray StreamCacheWorker::playlist(const QByteArray &body, const Resource &resource) {
    QByteArray result;
    result.reserve(body.size() + 16);
    QStringList children;
    const QRegularExpression uri(QStringLiteral("URI=\"([^\"]+)\""));
    const bool fragmentedMp4 = body.contains("#EXT-X-MAP:");
    for (QByteArray line : body.split('\n')) {
        line = line.trimmed();
        if (!line.isEmpty() && !line.startsWith('#')) {
            const QUrl local = map(resource.remote.resolved(QUrl(QString::fromUtf8(line))), resource.root,
                                   fragmentedMp4 ? QStringLiteral("m4s") : QString{});
            children.append(local.path().mid(1)); line = local.toEncoded();
        } else if (line.startsWith('#') && line.contains("URI=\"")) {
            QString text = QString::fromUtf8(line);
            auto matches = uri.globalMatch(text);
            QList<QRegularExpressionMatch> found;
            while (matches.hasNext()) found.append(matches.next());
            for (auto it = found.crbegin(); it != found.crend(); ++it) {
                const QUrl local = map(resource.remote.resolved(QUrl(it->captured(1))), resource.root,
                                       line.startsWith("#EXT-X-MAP:") ? QStringLiteral("mp4") : QString{});
                children.prepend(local.path().mid(1));
                text.replace(it->capturedStart(1), it->capturedLength(1), local.toString());
            }
            line = text.toUtf8();
        }
        result += line + '\n';
    }
    // Полное скачивание разрешено только для конечного плейлиста (не live).
    if (body.contains("#EXT-X-ENDLIST")) {
        auto &all = m_children[resource.root];
        for (const auto &key : children) if (!all.contains(key)) all.append(key);
        if (m_root == resource.root) {
            for (const auto &key : children) if (!m_pending.contains(key)) m_pending.append(key);
            if (!m_timer.isActive() && !m_background) m_timer.start(2000);
        }
    }
    return result;
}
void StreamCacheWorker::accept() {
    while (auto *socket = m_server.nextPendingConnection()) {
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        auto input = std::make_shared<QByteArray>();
        auto *deadline = new QTimer(socket); deadline->setSingleShot(true);
        connect(deadline, &QTimer::timeout, socket, &QTcpSocket::disconnectFromHost);
        deadline->start(20000);
        connect(socket, &QTcpSocket::readyRead, this, [this, socket, input, deadline] {
            *input += socket->readAll();
            if (input->size() > 16384) { socket->disconnectFromHost(); return; }
            if (!input->contains("\r\n\r\n")) return;
            deadline->stop();
            disconnect(socket, &QTcpSocket::readyRead, this, nullptr);
            const auto lines = input->split('\n');
            const auto request = lines.first().trimmed().split(' ');
            if (request.size() != 3 || (request[0] != "GET" && request[0] != "HEAD")) { respond(socket, 405, {}); return; }
            const QString key = QString::fromLatin1(request[1].mid(1));
            if (!m_resources.contains(key)) { respond(socket, 404, {}); return; }
            QByteArray range;
            for (const auto &line : lines) if (line.toLower().startsWith("range:")) range = line.mid(6).trimmed();
            socket->setProperty("sourceRoot", m_resources.value(key).root);
            fetch(key, socket, range, request[0] == "HEAD");
        });
    }
}
void StreamCacheWorker::fetch(const QString &key, QPointer<QTcpSocket> socket, QByteArray range, bool head, int attempt) {
    if (!m_resources.contains(key)) { respond(socket, 404, {}, {}, {}, head); return; }
    if (auto *entry = m_cache.object(key)) {
        QFile file(entry->file);
        if (file.open(QIODevice::ReadOnly)) {
            const qint64 size = file.size();
            QByteArray body, extra = "Accept-Ranges: bytes\r\n";
            int status = 200;
            qint64 length = size, start = 0;
            if (!range.isEmpty()) {
                const auto match = QRegularExpression(QStringLiteral("^bytes=(\\d*)-(\\d*)$")).match(QString::fromLatin1(range));
                if (!match.hasMatch() || (match.captured(1).isEmpty() && match.captured(2).isEmpty())) { respond(socket, 416, {}); return; }
                bool startValid = true, endValid = true;
                if (!match.captured(1).isEmpty()) match.captured(1).toLongLong(&startValid);
                if (!match.captured(2).isEmpty()) match.captured(2).toLongLong(&endValid);
                if (!startValid || !endValid) { respond(socket, 416, {}, {}, "Content-Range: bytes */" + QByteArray::number(size) + "\r\n", head); return; }
                start = match.captured(1).isEmpty() ? qMax<qint64>(0, size - match.captured(2).toLongLong()) : match.captured(1).toLongLong();
                const qint64 end = match.captured(1).isEmpty() || match.captured(2).isEmpty() ? size - 1 : qMin(size - 1, match.captured(2).toLongLong());
                if (start > end || start >= size) { respond(socket, 416, {}, {}, "Content-Range: bytes */" + QByteArray::number(size) + "\r\n"); return; }
                extra += "Content-Range: bytes " + QByteArray::number(start) + '-' + QByteArray::number(end) + '/' + QByteArray::number(size) + "\r\n";
                length = end - start + 1; status = 206;
            }
            if (!head) {
                // Read only the requested slice instead of the whole object.
                if (status == 206) file.seek(start);
                body = file.read(length);
            }
            respond(socket, status, body, entry->type, extra, head, length); return;
        }
        m_cache.remove(key);
    }
    // Completed atomic objects can satisfy every waiter from one upstream GET.
    // Preserve useful background bytes rather than aborting them on each read.
    if (socket && !head && range.isEmpty()) {
        if (auto existing = m_inflight.value(key); existing && !existing->isFinished()) {
            existing->setProperty("demandWaiters", existing->property("demandWaiters").toInt() + 1);
            ++m_foreground;
            auto waiting = std::make_shared<bool>(true);
            auto release = [this, waiting, existing] {
                if (!*waiting) return;
                *waiting = false; --m_foreground;
                if (existing) {
                    const int remaining = qMax(0, existing->property("demandWaiters").toInt() - 1);
                    existing->setProperty("demandWaiters", remaining);
                    if (!remaining && existing->property("cancelWhenIdle").toBool() && !existing->isFinished()) existing->abort();
                }
            };
            connect(socket, &QTcpSocket::disconnected, this, release);
            connect(existing, &QNetworkReply::finished, socket, [this, key, socket, attempt, existing, release] {
                release();
                if (!socket || socket->state() != QAbstractSocket::ConnectedState) return;
                if (!m_resources.contains(key)) { respond(socket, 404, {}); return; }
                if (!m_cache.contains(key) && !m_inflight.contains(key) && existing &&
                    (existing->error() != QNetworkReply::NoError || existing->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() >= 400)) {
                    respond(socket, 502, {}); return;
                }
                fetch(key, socket, {}, false, attempt);
            });
            return;
        }
    }
    const bool background = !socket;
    if (!background) ++m_foreground;
    QNetworkRequest request(m_resources.value(key).remote);
    request.setRawHeader("Accept-Encoding", "identity");
    if (request.url().host() == "scrip-auth.scrip-desktop-aca3d9.workers.dev")
        request.setRawHeader("User-Agent", "Sange/" + QCoreApplication::applicationVersion().toUtf8());
    request.setTransferTimeout(background ? 5000 : 20000);
    request.setPriority(background ? QNetworkRequest::LowPriority : QNetworkRequest::HighPriority);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    if (!range.isEmpty()) request.setRawHeader("Range", range);
    auto *reply = head ? m_network.head(request) : m_network.get(request);
    const bool shareable = !head && range.isEmpty() && (background ||
        m_resources.value(key).remote.toString(QUrl::FullyEncoded) != m_resources.value(key).root || request.url().path().endsWith(".m3u8"));
    if (shareable) m_inflight.insert(key, reply);
    reply->setProperty("sourceRoot", m_resources.value(key).root);
    if (background) { m_background = reply; reply->setProperty("cacheKey", key); }

    // HLS demuxers may treat a truncated segment as EOF and never recover after
    // a seek. Keep small HLS objects atomic so a failed download can be retried
    // before any successful HTTP response reaches the player.
    // Playlist membership is authoritative: CDN segment URLs need not have an
    // extension or a media MIME type. This also covers initialization/key URIs.
    const bool child = m_resources.value(key).remote.toString(QUrl::FullyEncoded) != m_resources.value(key).root;
    struct Download { QByteArray body; qint64 received = 0; bool headers = false; bool manifest = false; bool atomic = false; bool tooLarge = false; QElapsedTimer clock; };
    auto state = std::make_shared<Download>();
    state->clock.start();
    if (socket) connect(socket, &QTcpSocket::disconnected, reply, [reply, state, head] {
        if (reply->isFinished()) return;
        bool hasLength = false;
        const auto length = reply->rawHeader("Content-Length").toLongLong(&hasLength);
        // A decoder may close immediately after reading the complete body, before Qt
        // processes upstream completion. Allow that response to enter the cache.
        if (!head && hasLength && length > 0 && !reply->hasRawHeader("Content-Encoding")
            && state->received == length) return;
        reply->abort();
    });
    auto drain = [=] {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status < 200 || status >= 300) return;
        const QByteArray type = reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
        state->manifest = !head && (type.contains("mpegurl") || reply->url().path().endsWith(".m3u8"));
        state->atomic = child && !head;
        if (!state->manifest && !state->atomic && socket && !state->headers) {
            state->headers = true;
            QByteArray headers = "HTTP/1.0 " + QByteArray::number(status) + " OK\r\nConnection: close\r\nContent-Type: " + type + "\r\n";
            for (const auto &name : {QByteArray("Content-Length"), QByteArray("Content-Range"), QByteArray("Accept-Ranges")})
                if (reply->hasRawHeader(name)) headers += name + ": " + reply->rawHeader(name) + "\r\n";
            socket->write(headers + "\r\n");
        }
        const QByteArray chunk = reply->isReadable() ? reply->readAll() : QByteArray{};
        state->received += chunk.size();
        if (!state->manifest && !state->atomic && socket && !head) socket->write(chunk);
        if (!state->tooLarge) {
            if (state->headers && !range.isEmpty()) {
                // Already relayed to the player, and a Range response is
                // never cached, so a second in-RAM copy would be pure waste.
                state->tooLarge = true;
            } else {
                state->body += chunk;
                if (state->body.size() > maximumObject) { state->body.clear(); state->tooLarge = true; if (background || state->manifest || state->atomic) reply->abort(); }
            }
        }
    };
    connect(reply, &QNetworkReply::readyRead, this, drain);
    connect(reply, &QNetworkReply::finished, this, [=, this] {
        drain();
        if (m_inflight.value(key) == reply) m_inflight.remove(key);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        bool lengthValid = true;
        if (!head && reply->hasRawHeader("Content-Length") && !reply->hasRawHeader("Content-Encoding")) {
            bool parsed = false;
            const qint64 expected = reply->rawHeader("Content-Length").toLongLong(&parsed);
            lengthValid = parsed && expected >= 0 && state->received == expected;
        }
        const bool currentResource = m_resources.contains(key);
        const bool ok = currentResource && lengthValid && reply->error() == QNetworkReply::NoError && status >= 200 && status < 300 && (!(state->atomic || state->manifest) || !state->tooLarge);
        if ((!ok && reply->error() != QNetworkReply::OperationCanceledError) || state->clock.elapsed() >= 2000) {
            // Local random object ID only; never log CDN URLs, headers or tokens.
            qInfo().noquote() << "SangeMedia object" << key.left(8) << "background" << background
                << "attempt" << attempt << "http" << status << "network_error" << int(reply->error())
                << "bytes" << state->received << "length_valid" << lengthValid
                << "atomic" << state->atomic << "headers_sent" << state->headers
                << "too_large" << state->tooLarge << "elapsed_ms" << state->clock.elapsed();
        }
        QByteArray type = reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
        // Only completed media playlists are immutable. Live/event playlists must
        // be fetched again so the player can discover newly published segments.
        const bool cacheable = !state->manifest || state->body.contains("#EXT-X-ENDLIST");
        if (ok && state->manifest && !state->tooLarge) { state->body = playlist(state->body, {reply->url(), m_resources.value(key).root}); type = "application/vnd.apple.mpegurl"; }
        if (ok && cacheable && !head && range.isEmpty() && status == 200 && !state->tooLarge) {
            const QString path = m_directory.filePath(QString::number(++m_serial));
            QFile file(path);
            if (file.open(QIODevice::WriteOnly) && file.write(state->body) == state->body.size()) {
                file.close(); m_cache.insert(key, new Entry{path, type}, qMax(1, int(state->body.size())));
            } else { file.close(); QFile::remove(path); }
        }
        const bool retry = currentResource && !ok && !background && socket &&
            socket->state() == QAbstractSocket::ConnectedState && !state->headers && attempt < 2 &&
            reply->error() != QNetworkReply::OperationCanceledError &&
            (status == 0 || status == 200 || status == 206 || status >= 500);
        if (retry) {
            --m_foreground;
            reply->deleteLater();
            fetch(key, socket, range, head, attempt + 1);
            return;
        }
        if (socket) {
            if (!state->headers) respond(socket, ok ? status : currentResource ? 502 : 404, ok ? state->body : QByteArray{}, type,
                ok && reply->hasRawHeader("Content-Range") ? "Content-Range: " + reply->rawHeader("Content-Range") + "\r\n" : QByteArray{}, head);
            else socket->disconnectFromHost();
        }
        if (m_background == reply) m_background.clear();
        reply->deleteLater();
        if (!background) --m_foreground;
        if (!m_root.isEmpty() && !m_timer.isActive()) m_timer.start(500);
    });
}
void StreamCacheWorker::next() {
    if (!m_backgroundEnabled || m_root.isEmpty() || m_background) return;
    if (m_foreground > 0) { m_timer.start(500); return; }
    while (!m_pending.isEmpty()) {
        const QString key = m_pending.takeFirst();
        if (m_resources.value(key).root != m_root || m_cache.contains(key)) continue;
        fetch(key); return;
    }
}

StreamCache::StreamCache(QObject *parent) : QObject(parent) {
    // Construct all network objects and timers in their owning thread.
    auto *context = new QObject;
    context->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, context, &QObject::deleteLater);
    m_thread.setObjectName(QStringLiteral("SangeStreamCache"));
    m_thread.start();
    QMetaObject::invokeMethod(context, [this, context] {
        m_worker = new StreamCacheWorker(context);
    }, Qt::BlockingQueuedConnection);
}
StreamCache::~StreamCache() {
    m_thread.quit();
    m_thread.wait();
}
QUrl StreamCache::source(const QUrl &remote) {
    QUrl result;
    QMetaObject::invokeMethod(m_worker, [&] { result = m_worker->source(remote); }, Qt::BlockingQueuedConnection);
    return result;
}
void StreamCache::suspend() {
    QMetaObject::invokeMethod(m_worker, [this] { m_worker->suspend(); }, Qt::BlockingQueuedConnection);
}
void StreamCache::setBackgroundEnabled(bool enabled) {
    QMetaObject::invokeMethod(m_worker, [this, enabled] { m_worker->setBackgroundEnabled(enabled); }, Qt::BlockingQueuedConnection);
}
void StreamCache::discard(const QUrl &local) {
    QMetaObject::invokeMethod(m_worker, [this, local] { m_worker->discard(local); }, Qt::BlockingQueuedConnection);
}
void StreamCache::interrupt(const QUrl &local) {
    QMetaObject::invokeMethod(m_worker, [this, local] { m_worker->interrupt(local); }, Qt::BlockingQueuedConnection);
}
void StreamCache::warm(const QUrl &local) {
    QMetaObject::invokeMethod(m_worker, [this, local] { m_worker->warm(local); }, Qt::BlockingQueuedConnection);
}
