#include "progressstore.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>

ProgressStore::ProgressStore() : m_worker(new QObject) {
    m_worker->moveToThread(&m_thread);
    QObject::connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread.setObjectName(QStringLiteral("SangeProgressStore"));
    m_thread.start();
}
ProgressStore::~ProgressStore() {
    flush();
    m_thread.quit(); m_thread.wait();
}
void ProgressStore::submit(const QString &path, const QVariantMap &position, const QString &mode) {
    QMetaObject::invokeMethod(m_worker, [this, path, position, mode] {
        if (m_path != path) {
            m_path = path; m_data = {};
            QFile file(path);
            if (file.open(QIODevice::ReadOnly) && file.size() <= 4096)
                m_data = QJsonDocument::fromJson(file.readAll()).object();
        }
        const auto record = QJsonObject::fromVariantMap(position);
        const bool wave = mode == "library" || mode == "discovery";
        if (m_data.value("current") == record && (!wave || m_data.value(mode) == record)) return;
        auto next = m_data;
        next["current"] = record;
        if (wave) next[mode] = record;
        if (!QDir().mkpath(QFileInfo(path).absolutePath())) return;
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return;
        const auto bytes = QJsonDocument(next).toJson(QJsonDocument::Compact);
        if (file.write(bytes) == bytes.size() && file.commit()) m_data = next;
    }, Qt::QueuedConnection);
}
void ProgressStore::flush() {
    QMetaObject::invokeMethod(m_worker, [] {}, Qt::BlockingQueuedConnection);
}
void ProgressStore::reset() {
    QMetaObject::invokeMethod(m_worker, [this] { m_path.clear(); m_data = {}; }, Qt::QueuedConnection);
}
