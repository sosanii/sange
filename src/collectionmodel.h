#pragma once
#include <QAbstractListModel>
#include <QThread>
#include <QTimer>
#include <QVariantList>
#include <atomic>

// Stable model slots preserve delegates when a filter or sort result changes.
// Jobs use immutable value snapshots and discard superseded generations.
class CollectionModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QVariantList sourceRows READ sourceRows WRITE setSourceRows NOTIFY sourceRowsChanged)
    Q_PROPERTY(QVariantList rows READ rows NOTIFY rowsChanged)
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY optionsChanged)
    Q_PROPERTY(QString sortKey READ sortKey WRITE setSortKey NOTIFY optionsChanged)
    Q_PROPERTY(bool descending READ descending WRITE setDescending NOTIFY optionsChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
public:
    explicit CollectionModel(QObject *parent = nullptr);
    ~CollectionModel() override;
    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : m_rows.size(); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override { return {{Qt::UserRole + 1, "modelData"}}; }
    QVariantList sourceRows() const { return m_source; }
    QVariantList rows() const { return m_rows; }
    QString query() const { return m_query; }
    QString sortKey() const { return m_sort; }
    bool descending() const { return m_descending; }
    bool busy() const { return m_busy; }
    void setSourceRows(const QVariantList &rows);
    void setQuery(const QString &query);
    void setSortKey(const QString &key);
    void setDescending(bool descending);
signals:
    void sourceRowsChanged();
    void rowsChanged();
    void optionsChanged();
    void busyChanged();
private:
    void schedule();
    void calculate();
    void accept(const QVariantList &rows);
    QThread m_thread;
    QObject *m_worker;
    QTimer m_debounce;
    std::atomic<quint64> m_generation{0};
    QVariantList m_source, m_rows;
    QString m_query, m_sort = "source";
    bool m_descending = false, m_busy = false;
};
