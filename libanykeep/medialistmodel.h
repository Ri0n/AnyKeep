#ifndef ANYKEEP_MEDIALISTMODEL_H
#define ANYKEEP_MEDIALISTMODEL_H

#include "mediareference.h"
#include "mediasource.h"

#include <QAbstractListModel>

namespace AnyKeep {

// A source-independent, ordered snapshot. Providers supply descriptors, never
// viewer state. Source descriptors can be unretained; opening a source acquires
// its own local-media lease.
class ANYKEEP_EXPORT MediaListModel final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    using CachedMediaFactory = std::function<std::unique_ptr<MediaSource>(const MediaReference &)>;
    struct Entry {
        QString token;
        MediaReference reference;
        bool localAvailable = false;
        QString title {};
    };
    using Factories = QList<CachedMediaFactory>;

    explicit MediaListModel(QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = {}) const override;
    int count() const { return rowCount(); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    void replace(QList<Entry> entries, Factories factories = {});
    const QList<Entry> &entries() const { return entries_; }
    const Factories &factories() const { return factories_; }
    Entry entry(int row) const;
    Q_INVOKABLE int indexOf(const QString &token) const;
    Q_INVOKABLE QVariantMap fileInfo(const QString &token) const;
    MediaSourceFactory sourceFactory(int row) const;

    static bool previewable(const MediaReference &reference);
    static QString fileName(const MediaReference &reference);
    static std::unique_ptr<MediaSource> localSource(const MediaReference &reference, const Factories &factories = {});
signals:
    void countChanged();
private:
    QList<Entry> entries_;
    Factories factories_;
    QHash<QString, int> rows_;
};

} // namespace AnyKeep
#endif
