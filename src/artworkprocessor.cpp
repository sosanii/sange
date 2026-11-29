#include "artworkprocessor.h"
#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QSaveFile>

ArtworkProcessor::ArtworkProcessor(QObject *parent) : QObject(parent), m_worker(new QObject) {
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread.setObjectName(QStringLiteral("SangeArtwork")); m_thread.start();
}
ArtworkProcessor::~ArtworkProcessor() { cancel(); m_thread.quit(); m_thread.wait(); }
void ArtworkProcessor::cancel() { ++m_generation; }
void ArtworkProcessor::process(const QByteArray &bytes, const QString &path) {
    const auto generation = ++m_generation;
    QMetaObject::invokeMethod(m_worker, [this, generation, bytes, path] {
        if (generation != m_generation.load() || bytes.size() > 2 * 1024 * 1024) return;
        QBuffer buffer; buffer.setData(bytes); buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        const auto size = reader.size();
        if (!size.isValid() || qint64(size.width()) * size.height() > 4 * 1024 * 1024) return;
        reader.setScaledSize(size.scaled(256, 256, Qt::KeepAspectRatio));
        auto image = reader.read();
        if (image.isNull() || generation != m_generation.load()) return;
        image = image.scaled(256, 256, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        if (!QDir().mkpath(QFileInfo(path).absolutePath())) return;
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || !image.save(&file, "PNG") || generation != m_generation.load() || !file.commit()) return;
        QMetaObject::invokeMethod(this, [this, generation, path] { if (generation == m_generation.load()) emit ready(path); }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}
