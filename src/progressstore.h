#pragma once
#include <QJsonObject>
#include <QObject>
#include <QThread>
#include <QVariantMap>

// Serialized writes never share the GUI event loop. flush() is reserved for
// account boundaries, restoration and shutdown, not periodic checkpoints.
class ProgressStore {
public:
    ProgressStore();
    ~ProgressStore();
    void submit(const QString &path, const QVariantMap &position, const QString &mode);
    void flush();
    void reset();
private:
    QThread m_thread;
    QObject *m_worker;
    QString m_path;
    QJsonObject m_data;
};
