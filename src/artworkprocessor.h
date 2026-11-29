#pragma once
#include <QObject>
#include <QThread>
#include <atomic>

// Bounded image decoding, scaling, encoding and atomic disk writes off the UI.
class ArtworkProcessor : public QObject {
    Q_OBJECT
public:
    explicit ArtworkProcessor(QObject *parent = nullptr);
    ~ArtworkProcessor() override;
    void cancel();
    void process(const QByteArray &bytes, const QString &path);
signals:
    void ready(const QString &path);
private:
    QThread m_thread;
    QObject *m_worker;
    std::atomic<quint64> m_generation{0};
};
