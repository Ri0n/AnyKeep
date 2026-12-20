#include "medialistmodel.h"

#include "localmediastore.h"
#include "utils.h"

#include <QFileInfo>
#include <utility>

namespace AnyKeep {
namespace {
    enum Role { TokenRole = Qt::UserRole + 1, NameRole, TypeRole, SizeRole, LocalRole, PreviewRole };
}

MediaListModel::MediaListModel(QObject *parent) : QAbstractListModel(parent) {}

int MediaListModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(entries_.size());
}

QVariant MediaListModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= count())
        return {};
    const auto &item = entries_.at(index.row());
    switch (role) {
    case TokenRole: return item.token;
    case Qt::DisplayRole:
    case NameRole: return fileName(item.reference);
    case TypeRole: return item.reference.mediaType;
    case SizeRole: return item.reference.size;
    case LocalRole: return item.localAvailable;
    case PreviewRole: return previewable(item.reference);
    default: return {};
    }
}

QHash<int, QByteArray> MediaListModel::roleNames() const
{
    return {{TokenRole, "token"}, {NameRole, "fileName"}, {TypeRole, "mediaType"},
            {SizeRole, "size"}, {LocalRole, "localAvailable"}, {PreviewRole, "previewable"}};
}

void MediaListModel::replace(QList<Entry> entries, Factories factories)
{
    beginResetModel();
    entries_ = std::move(entries);
    factories_ = std::move(factories);
    rows_.clear();
    for (int row = 0; row < count(); ++row)
        rows_.insert(entries_.at(row).token, row);
    endResetModel();
    emit countChanged();
}

MediaListModel::Entry MediaListModel::entry(int row) const
{
    return entries_.value(row);
}

int MediaListModel::indexOf(const QString &token) const { return rows_.value(token, -1); }

QVariantMap MediaListModel::fileInfo(const QString &token) const
{
    const auto item = entry(indexOf(token));
    const bool visual = previewable(item.reference);
    return {{QStringLiteral("previewable"), visual}, {QStringLiteral("localAvailable"), item.localAvailable},
            {QStringLiteral("viewAvailable"), item.localAvailable || visual}};
}

bool MediaListModel::previewable(const MediaReference &reference)
{
    return reference.isValid() && (reference.mediaType.startsWith(QLatin1String("image/"))
        || reference.mediaType.startsWith(QLatin1String("audio/"))
        || reference.mediaType.startsWith(QLatin1String("video/")));
}

QString MediaListModel::fileName(const MediaReference &reference)
{
    auto name = reference.originalName.isEmpty() ? reference.portableName : reference.originalName;
    name.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return Utils::portableFileName(QFileInfo(name).fileName(), QStringLiteral("attachment"));
}

std::unique_ptr<MediaSource> MediaListModel::localSource(const MediaReference &reference, const Factories &factories)
{
    auto *store = LocalMediaStore::instance();
    if (store->contains(reference))
        return createLocalMediaSource(reference, store);
    if (auto source = LocalMediaStore::cachedMediaSource(reference))
        return source;
    // Some publication journal entries have snapshot-only wire parameters.
    for (const auto &factory : factories) {
        if (auto source = factory(reference))
            return source;
    }
    return {};
}

MediaSourceFactory MediaListModel::sourceFactory(int row) const
{
    auto reference = entry(row).reference;
    if (!reference.isValid())
        return {};
    LocalMediaStore::retain(reference);
    return [reference, factories = factories_] { return localSource(reference, factories); };
}

} // namespace AnyKeep
