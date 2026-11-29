#include "collectionmodel.h"
#include "trackmetadata.h"
#include <QCollator>
#include <QDateTime>
#include <QCoreApplication>
#include <qqml.h>
#include <algorithm>
#include <cmath>

CollectionModel::CollectionModel(QObject *parent) : QAbstractListModel(parent), m_worker(new QObject) {
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread.setObjectName(QStringLiteral("SangeCollection")); m_thread.start();
    m_debounce.setSingleShot(true); m_debounce.setInterval(120);
    connect(&m_debounce, &QTimer::timeout, this, &CollectionModel::calculate);
}
CollectionModel::~CollectionModel() {
    ++m_generation; m_thread.quit(); m_thread.wait();
}
QVariant CollectionModel::data(const QModelIndex &index, int role) const {
    return index.isValid() && index.row() >= 0 && index.row() < m_rows.size() && role == Qt::UserRole + 1 ? m_rows[index.row()] : QVariant{};
}
void CollectionModel::setSourceRows(const QVariantList &rows) {
    if (m_source == rows) return;
    m_source = rows; emit sourceRowsChanged(); schedule();
    if (m_query.trimmed().isEmpty() && m_sort == "source") { m_debounce.stop(); accept(rows); }
}
void CollectionModel::setQuery(const QString &query) { if (query != m_query) { m_query = query; emit optionsChanged(); schedule(); } }
void CollectionModel::setSortKey(const QString &key) { if (key != m_sort) { m_sort = key; emit optionsChanged(); schedule(); } }
void CollectionModel::setDescending(bool value) { if (value != m_descending) { m_descending = value; emit optionsChanged(); schedule(); } }
void CollectionModel::schedule() {
    ++m_generation;
    if (!m_busy) { m_busy = true; emit busyChanged(); }
    m_debounce.start();
}
void CollectionModel::calculate() {
    const auto generation = m_generation.load();
    const auto source = m_source;
    const auto query = m_query.trimmed().toLower(), sort = m_sort;
    const bool descending = m_descending;
    QMetaObject::invokeMethod(m_worker, [this, generation, source, query, sort, descending] {
        struct Row { QVariant value; QString text; double number = 0; bool missing = false; };
        std::vector<Row> selected; selected.reserve(source.size());
        for (const auto &value : source) {
            if (generation != m_generation.load()) return;
            const auto track = value.toMap();
            const auto artist = TrackMetadata::displayArtist(track);
            if (!query.isEmpty() && !track.value("title").toString().toLower().contains(query)
                && !artist.toLower().contains(query) && !track.value("user").toMap().value("username").toString().toLower().contains(query)) continue;
            Row row; row.value = value;
            const auto key = track.value(sort);
            row.missing = !key.isValid() || key.isNull() || key.toString().isEmpty();
            if (sort == "artist") { row.text = artist; row.missing = artist.isEmpty(); }
            else if (sort == "created_at") {
                auto date = QDateTime::fromString(key.toString(), Qt::ISODate);
                if (!date.isValid()) date = QDateTime::fromString(key.toString(), "yyyy/MM/dd HH:mm:ss t");
                row.missing = !date.isValid(); row.number = date.toMSecsSinceEpoch();
            } else if (sort == "duration") { bool ok; row.number = key.toDouble(&ok); row.missing |= !ok || !std::isfinite(row.number); }
            else row.text = key.toString();
            selected.push_back(std::move(row));
        }
        if (sort != "source") {
            QCollator collator;
            std::stable_sort(selected.begin(), selected.end(), [&](const Row &a, const Row &b) {
                if (a.missing != b.missing) return !a.missing;
                if (a.missing) return false;
                const int order = sort == "duration" || sort == "created_at" ? (a.number > b.number) - (a.number < b.number) : collator.compare(a.text, b.text);
                return descending ? order > 0 : order < 0;
            });
        }
        if (generation != m_generation.load()) return;
        QVariantList rows; rows.reserve(selected.size());
        for (auto &row : selected) rows.append(std::move(row.value));
        QMetaObject::invokeMethod(this, [this, generation, rows] { if (generation == m_generation.load()) accept(rows); }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}
void CollectionModel::accept(const QVariantList &rows) {
    const int common = qMin(m_rows.size(), rows.size());
    int firstChanged = -1;
    for (int i = 0; i < common; ++i) {
        if (m_rows[i] != rows[i]) {
            m_rows[i] = rows[i];
            if (firstChanged < 0) firstChanged = i;
        } else if (firstChanged >= 0) {
            emit dataChanged(index(firstChanged), index(i - 1)); firstChanged = -1;
        }
    }
    if (firstChanged >= 0) emit dataChanged(index(firstChanged), index(common - 1));
    if (rows.size() < m_rows.size()) { beginRemoveRows({}, rows.size(), m_rows.size() - 1); m_rows.resize(rows.size()); endRemoveRows(); }
    else if (rows.size() > m_rows.size()) { beginInsertRows({}, m_rows.size(), rows.size() - 1); for (int i = common; i < rows.size(); ++i) m_rows.append(rows[i]); endInsertRows(); }
    emit rowsChanged();
    if (m_busy) { m_busy = false; emit busyChanged(); }
}
static void registerCollectionModel() { qmlRegisterType<CollectionModel>("SCrip.Native", 1, 0, "CollectionModel"); }
Q_COREAPP_STARTUP_FUNCTION(registerCollectionModel)
