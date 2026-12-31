#include "medialistmodel.h"

#include "localmediastore.h"
#include "utils.h"
#include "mediarangeservice.h"

#include <QPointer>

#include <QFileInfo>
#include <utility>

namespace AnyKeep {
namespace {
    enum Role { TokenRole = Qt::UserRole + 1, NameRole, TypeRole, SizeRole, LocalRole, PreviewRole };
}

MediaListModel::MediaListModel(QObject *parent) : QAbstractListModel(parent) {}

MediaListModel::~MediaListModel()
{
    if (cancelRange_)
        cancelRange_();
}

void MediaListModel::downloadMissing(const QString &token)
{
    const auto item = entry(indexOf(token));
    if (downloading() || !item.reference.isValid() || item.reference.remoteData.isEmpty()
        || item.reference.size <= 0 || item.localAvailable)
        return;
    download_ = item.reference;
    LocalMediaStore::retain(download_, QStringLiteral("download"));
    emit downloadingChanged();
    if (downloading())
        readNextRange(0);
}

void MediaListModel::cancelDownload()
{
    if (!downloading())
        return;
    ++requestId_;
    if (auto cancel = std::exchange(cancelRange_, {}))
        cancel();
    download_ = {};
    emit downloadingChanged();
}

void MediaListModel::readNextRange(qint64 offset)
{
    // The provider owns the encrypted cache. Never buffer the whole file or
    // discard existing chunks. Queue continuations even on synchronous hits.
    const auto length = qMin<qint64>(1024 * 1024, download_.size - offset);
    const auto request = ++requestId_;
    cancelRange_ = MediaRangeService::readRangeAsync(download_, offset, length,
        [self = QPointer<MediaListModel>(this), request, offset, length](QByteArray data, QString error) {
            if (!self)
                return;
            const auto count = data.size();
            QMetaObject::invokeMethod(self.data(), [self, request, offset, length, count, error] {
                if (!self || self->requestId_ != request)
                    return;
                self->cancelRange_ = {};
                if (error.isEmpty() && count > 0 && count <= length && offset + count < self->download_.size) {
                    self->readNextRange(offset + count);
                    return;
                }
                self->download_ = {};
                emit self->downloadingChanged();
                emit self->downloadFinished(error.isEmpty() && count != length
                    ? QStringLiteral("Incomplete media range") : error);
            }, Qt::QueuedConnection);
        });
}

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
    cancelDownload();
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
    LocalMediaStore::retain(reference, QStringLiteral("read"));
    return [reference, factories = factories_] { return localSource(reference, factories); };
}

} // namespace AnyKeep
