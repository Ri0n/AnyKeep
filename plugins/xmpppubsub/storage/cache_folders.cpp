#include "xmppstorage.h"

#include "private.h"
#ifdef ANYKEEP_XMPP_BACKEND_IRIS
#include "iris/irisjinglepublicationprovider.h"
#endif

#include "draftmanager.h"
#include "fileremotecachestore.h"
#include "foldercatalogmanager.h"
#include "localdatakeystore.h"
#include "notedata.h"
#include "remotecachestore.h"
#include "utils.h"
#include "xmppbackend.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QTimer>

#include <algorithm>
#include <memory>
#include <utility>

namespace AnyKeep {

using namespace XmppStoragePrivate;

Note XmppStorage::fromRemote(const XmppRemoteNote &remote)
{
    Note note(new NoteData(this));
    applyRemote(note, remote);
    return note;
}

Note XmppStorage::mergeRemoteIndex(const XmppRemoteNote &remote, const Note &cached)
{
    if (remote.contentPresent || !cached.isLoaded())
        return fromRemote(remote);
    if (cached.backendValue(ContentRevisionBackendKey).toString() == remote.contentRevision) {
        auto current = fromRemote(remote);
        current.setText(cached.text(), cached.format());
        current.setMedia(cached.media());
        current.setBackendValue(ContentRecordTemplateKey, cached.backendValue(ContentRecordTemplateKey));
        return current;
    }
    // Retain the complete last-known snapshot and its actual concurrency
    // token. Combining old text with a newer index token would allow a stale
    // offline edit to overwrite the remote body without a conflict.
    auto stale = cached;
    stale.setBackendValue(PendingRevisionBackendKey, remote.revision);
    return stale;
}

void XmppStorage::applyRemote(Note &note, const XmppRemoteNote &remote)
{
    note.setId(remote.id);
    note.setTitle(remote.title);
    note.setFormat(Note::Markdown);
    note.setLastChangeUTC(remote.modified);
    note.setBackendValue(QStringLiteral("revision"), remote.revision);
    note.setBackendValue(ContentRevisionBackendKey, remote.contentRevision);
    note.setBackendValue(QStringLiteral("parentRevision"), remote.parentRevision);
    note.setBackendValue(QStringLiteral("originId"), remote.originId);
    note.setBackendValue(IndexRecordTemplateKey, remote.indexRecordTemplate);
    note.setBackendValue(ContentRecordTemplateKey, remote.contentRecordTemplate);
    note.setBackendValue(FolderPathBackendKey, remote.folderPath);
    note.setBackendValue(SystemFolderBackendKey, remote.systemFolderId.toString(QUuid::WithoutBraces));
    note.setFavorite(remote.favorite);
    if (folderCatalogManager_ && folderCatalogManager_->isAvailable()) {
        note.setFolderId(folderCatalogManager_->catalog().folderForNote(systemName(), remote.id));
    } else {
        note.setFolderId({});
    }
    if (remote.contentPresent)
        note.setText(remote.content, Note::Markdown);
    else
        note.unload();
    note.setTags(remote.tags);
    QList<MediaReference> media;
    media.reserve(remote.media.size());
    const auto previous = cache_.value(remote.id);
    QHash<QUuid, MediaReference> local;
    if (!previous.isNull() && !remote.media.isEmpty()) {
        const auto attachments = previous.media();
        for (const auto &item : attachments) {
            if (item.hasContentFingerprint())
                local.insert(item.id, item);
        }
    }
    for (const auto &remoteMedia : remote.media) {
        auto reference = remoteMedia.reference;
        const auto it = local.constFind(reference.id);
        if (it != local.cend())
            restoreLocalBlob(reference, it.value());
        reference.remoteData.insert(QStringLiteral("xmpp.instance"), config_.instanceId);
        if (!remoteMedia.fileSharingXml.isEmpty())
            reference.remoteData.insert(QStringLiteral("xmpp.sfs"), remoteMedia.fileSharingXml);
        media.append(std::move(reference));
    }
    note.setMedia(media);
}

bool XmppStorage::folderPathForFolder(const QUuid &folderId, QStringList *path, QString *error) const
{
    if (path)
        path->clear();
    if (error)
        error->clear();
    if (folderId.isNull())
        return true;
    if (!folderCatalogManager_ || !folderCatalogManager_->isAvailable()) {
        if (error)
            *error = tr("The folder catalog is unavailable");
        return false;
    }

    const auto folderPath = folderCatalogManager_->catalog().pathForFolder(folderId);
    if (folderPath.isEmpty()) {
        if (error)
            *error = tr("The selected folder no longer exists");
        return false;
    }
    if (path)
        *path = folderPath;
    return true;
}

bool XmppStorage::resolveNoteFolder(const Note &note, QStringList &path, QUuid &systemFolderId, QString *error) const
{
    if (error)
        error->clear();

    // Catalog assignments are committed authority. A Note may still refer
    // to a legacy folder UUID after an imported bin has been canonicalized.
    const auto *assignment = !note.id().isEmpty() && folderCatalogManager_ && folderCatalogManager_->isAvailable()
        ? folderCatalogManager_->catalog().assignment(systemName(), note.id())
        : nullptr;
    const auto  folderId   = assignment ? (assignment->tombstone ? QUuid {} : assignment->folderId) : note.folderId();
    if (assignment || !folderId.isNull()) {
        systemFolderId = FolderCatalog::isRecycleBinId(folderId) ? folderId : QUuid {};
        return folderPathForFolder(folderId, &path, error);
    }
    path           = note.backendValue(FolderPathBackendKey).toStringList();
    systemFolderId = QUuid(note.backendValue(SystemFolderBackendKey).toString());
    return true;
}

bool XmppStorage::toRemote(const Note &note, XmppRemoteNote *remote, QString *error) const
{
    if (!remote)
        return false;

    XmppRemoteNote result;
    result.id              = note.id();
    result.revision        = note.backendValue(QStringLiteral("revision")).toString();
    result.contentRevision = note.backendValue(ContentRevisionBackendKey).toString();
    result.parentRevision  = note.backendValue(QStringLiteral("parentRevision")).toString();
    result.originId        = note.backendValue(QStringLiteral("originId")).toString();
    result.title           = note.title();
    result.content         = note.text();
    result.modified        = note.lastChangeUTC();
    const auto requestedModified
        = note.backendValue(QString::fromLatin1(RequestedModificationTimeBackendKey)).toDateTime();
    result.preserveModified = requestedModified.isValid();
    if (result.preserveModified)
        result.modified = requestedModified;
    result.format   = QStringLiteral("markdown");
    result.tags     = note.tags();
    result.favorite = note.isFavorite();
    for (const auto &reference : note.media()) {
        XmppRemoteMedia media;
        media.reference      = reference;
        media.fileSharingXml = reference.remoteData.value(QStringLiteral("xmpp.sfs")).toByteArray();
        result.media.append(std::move(media));
    }
    result.contentPresent        = note.isLoaded();
    result.indexRecordTemplate   = note.backendValue(IndexRecordTemplateKey).toByteArray();
    result.contentRecordTemplate = note.backendValue(ContentRecordTemplateKey).toByteArray();
    if (!resolveNoteFolder(note, result.folderPath, result.systemFolderId, error))
        return false;
    *remote = std::move(result);
    return true;
}

void XmppStorage::reconcileRemoteFolders(const QList<XmppRemoteNote> &notes)
{
    if (!folderCatalogManager_ || !folderCatalogManager_->isAvailable())
        return;

    QList<ProviderFolderPathAssignment> assignments;
    assignments.reserve(notes.size());
    for (const auto &remote : notes) {
        if (remote.id.isEmpty())
            continue;
        ProviderFolderPathAssignment assignment;
        assignment.noteId         = remote.id;
        assignment.path           = remote.folderPath;
        assignment.systemFolderId = remote.systemFolderId;
        assignment.modifiedAt     = remote.modified;
        assignments.append(std::move(assignment));
    }
    if (assignments.isEmpty())
        return;
    if (const auto result = folderCatalogManager_->reconcileProviderFolderPaths(systemName(), assignments))
        reportError(tr("Could not merge XMPP folders: %1").arg(result.message));
}

void XmppStorage::reconcileCachedFolders()
{
    if (!folderCatalogManager_ || !folderCatalogManager_->isAvailable())
        return;

    QList<XmppRemoteNote> notes;
    notes.reserve(cache_.size());
    for (const auto &cached : std::as_const(cache_)) {
        if (!cached.backendData().contains(FolderPathBackendKey))
            continue;
        XmppRemoteNote remote;
        remote.id             = cached.id();
        remote.modified       = cached.lastChangeUTC();
        remote.folderPath     = cached.backendValue(FolderPathBackendKey).toStringList();
        remote.systemFolderId = QUuid(cached.backendValue(SystemFolderBackendKey).toString());
        notes.append(std::move(remote));
    }
    reconcileRemoteFolders(notes);

    bool changed = false;
    for (auto it = cache_.begin(); it != cache_.end(); ++it) {
        const auto folderId = folderCatalogManager_->catalog().folderForNote(systemName(), it.key());
        if (it.value().folderId() == folderId)
            continue;
        it.value().setFolderId(folderId);
        changed = true;
    }
    if (changed)
        persistCache();
}

void XmppStorage::scheduleFolderPathSynchronization()
{
    if (folderPathUpdateScheduled_ || transportStopped() || errorState_ || !accessible_ || !folderCatalogManager_
        || !folderCatalogManager_->isAvailable()) {
        return;
    }
    folderPathUpdateScheduled_ = true;
    QTimer::singleShot(0, this, [this]() {
        folderPathUpdateScheduled_ = false;
        enqueueFolderPathUpdates();
    });
}

void XmppStorage::enqueueFolderPathUpdates()
{
    if (transportStopped() || errorState_ || !accessible_ || !folderCatalogManager_
        || !folderCatalogManager_->isAvailable()) {
        return;
    }

    // A durable Publish draft is the authoritative writer for its remote
    // index item, including its folder path. Do not send a competing index-only
    // update from the catalog synchronizer while that draft is pending.
    QSet<QString> pendingDraftNotes;
    for (const auto &draft : DraftManager::instance()->pendingDrafts()) {
        if (draft.operation == DraftRecord::Publish && draft.storageId == systemName()
            && !draft.remoteNoteId.isEmpty()) {
            pendingDraftNotes.insert(draft.remoteNoteId);
        }
    }

    const auto &catalog = folderCatalogManager_->catalog();
    for (const auto &cached : std::as_const(cache_)) {
        if (pendingDraftNotes.contains(cached.id()))
            continue;
        if (cached.isNull() || cached.id().isEmpty() || folderPathUpdateInFlight_.contains(cached.id()))
            continue;

        Note desired = cached;
        if (const auto *assignment = catalog.assignment(systemName(), cached.id()))
            desired.setFolderId(assignment->tombstone ? QUuid {} : assignment->folderId);
        else
            desired.setFolderId({});

        QStringList path;
        QUuid       systemFolderId;
        QString     error;
        if (!resolveNoteFolder(desired, path, systemFolderId, &error)) {
            reportError(tr("Could not resolve the XMPP folder path for a note: %1").arg(error));
            continue;
        }
        const bool samePath         = path == cached.backendValue(FolderPathBackendKey).toStringList();
        const bool sameSystemFolder = systemFolderId == QUuid(cached.backendValue(SystemFolderBackendKey).toString());
        if (samePath && sameSystemFolder)
            continue;
        if (!folderPathUpdateQueued_.contains(cached.id())) {
            folderPathUpdateQueued_.insert(cached.id());
            folderPathUpdateQueue_.append(cached.id());
        }
    }
    publishNextFolderPathUpdate();
}

void XmppStorage::publishNextFolderPathUpdate()
{
    if (folderPathUpdateRunning_ || transportStopped() || errorState_ || !accessible_)
        return;

    while (!folderPathUpdateQueue_.isEmpty()) {
        const auto noteId = folderPathUpdateQueue_.takeFirst();
        folderPathUpdateQueued_.remove(noteId);
        if (folderPathUpdateInFlight_.contains(noteId))
            continue;

        const auto cached = cache_.value(noteId);
        if (cached.isNull())
            continue;
        // The draft may have appeared after this item was enqueued.
        // Drop this stale queue entry; a successful draft publication will
        // re-evaluate the folder projection from the storage cache.
        if (DraftManager::instance()->pendingDraftForNote(systemName(), noteId))
            continue;

        Note desired = cached;
        if (folderCatalogManager_ && folderCatalogManager_->isAvailable()) {
            if (const auto *assignment = folderCatalogManager_->catalog().assignment(systemName(), noteId))
                desired.setFolderId(assignment->tombstone ? QUuid {} : assignment->folderId);
            else
                desired.setFolderId({});
        }

        XmppRemoteNote local;
        QString        error;
        if (!toRemote(desired, &local, &error)) {
            reportError(tr("Could not prepare an XMPP folder update: %1").arg(error));
            continue;
        }
        const bool samePath = local.folderPath == cached.backendValue(FolderPathBackendKey).toStringList();
        const bool sameSystemFolder
            = local.systemFolderId == QUuid(cached.backendValue(SystemFolderBackendKey).toString());
        if (samePath && sameSystemFolder)
            continue;
        if (local.revision.isEmpty())
            continue;

        folderPathUpdateRunning_ = true;
        folderPathUpdateInFlight_.insert(noteId);
        const auto config = config_;
        const auto epoch  = configEpoch_;
        QMetaObject::invokeMethod(
            backend_,
            [this, config, local = std::move(local), noteId, epoch]() {
                if (transportStopped() || epoch != configEpoch_)
                    return;
                backend_->setConfig(config);
                backend_->updateNoteIndexAsync(local, [this, noteId, epoch](XmppNoteResult result) {
                    QMetaObject::invokeMethod(
                        this,
                        [this, noteId, epoch, result = std::move(result)]() {
                            folderPathUpdateInFlight_.remove(noteId);
                            folderPathUpdateRunning_ = false;
                            if (transportStopped() || epoch != configEpoch_)
                                return;

                            if (!result.ok) {
                                if (result.remoteOnConflict) {
                                    reconcileRemoteFolders({ *result.remoteOnConflict });
                                    cache_.insert(result.remoteOnConflict->id, fromRemote(*result.remoteOnConflict));
                                    persistCache();
                                }
                                if (isStorageKeyMismatch(result.error))
                                    enterErrorState(result.error, true);
                                else if (result.retryable())
                                    handleTransientFailure(result.error, false);
                                else
                                    reportError(
                                        tr("Could not synchronize an XMPP folder change: %1").arg(result.error));
                            } else {
                                reconcileRemoteFolders({ result.note });
                                auto       changed  = fromRemote(result.note);
                                const auto previous = cache_.value(noteId);
                                if (!previous.isNull() && previous.isLoaded()) {
                                    changed.setText(previous.text(), previous.format());
                                    changed.setMedia(previous.media());
                                }
                                cache_.insert(noteId, changed);
                                cacheValid_ = accessible_ = true;
                                persistCache();
                                emit noteModified(changed);
                            }

                            QTimer::singleShot(0, this, &XmppStorage::publishNextFolderPathUpdate);
                        },
                        Qt::QueuedConnection);
                });
            },
            Qt::QueuedConnection);
        return;
    }
}

bool XmppStorage::openPersistentCache(const XmppConfig &config)
{
    if (config.instanceId.isEmpty()) {
        persistentCache_.reset();
        return false;
    }
    const auto cacheScope = XmppStoragePrivate::cacheScope(config);
    if (!persistentCache_ || persistentCacheInstanceId_ != cacheScope) {
        persistentCache_.reset();
        QString keyError;
        auto    localKey = LocalDataKeyStore::loadOrCreateMasterKey(&keyError);
        if (localKey.isEmpty()) {
            reportError(tr("The local note cache could not be opened: %1").arg(keyError));
            return false;
        }
        const auto path
            = FileRemoteCacheStore::profileCachePath(Utils::anykeepDataDir(), QStringLiteral("xmpppubsub"), cacheScope);
        persistentCache_           = std::make_unique<FileRemoteCacheStore>(path, cacheScope, std::move(localKey));
        persistentCacheInstanceId_ = cacheScope;
    }

    auto records = persistentCache_->records();
    if (!records) {
        // Preserve an unreadable offline manifest. Refreshing from the
        // server cannot reconstruct all of its local media ownership.
        persistentCache_.reset();
        reportError(tr("The local note cache could not be read: %1").arg(records.error.message));
        return false;
    }
#ifdef ANYKEEP_XMPP_BACKEND_IRIS
    IrisJinglePublicationProvider::restoreCachedBlobs(config, records.value);
#endif
    cache_.clear();
    for (const auto &record : std::as_const(records.value)) {
        Note note(new NoteData(this));
        note.setId(record.id);
        note.setTitle(record.title);
        note.setFormat(record.format);
        note.setLastChangeUTC(record.modified);
        note.setFolderId(record.folderId);
        note.setBackendData(record.backendData);
        note.setMedia(record.media);
        if (record.bodyPresent)
            note.setText(record.body, record.format);
        else
            note.unload();
        note.setTags(record.tags);
        cache_.insert(record.id, note);
    }
    cacheAvailable_ = !records.value.isEmpty();
    cacheValid_     = cacheAvailable_;
    reconcileCachedFolders();
    return true;
}

void XmppStorage::persistCache()
{
    cacheAvailable_ = !cache_.isEmpty();
    if (!persistentCache_)
        return;
    QList<RemoteCacheRecord> records;
    records.reserve(cache_.size());
    const auto now = QDateTime::currentDateTimeUtc();
    for (const auto &note : std::as_const(cache_)) {
        RemoteCacheRecord record;
        record.id          = note.id();
        record.title       = note.title();
        record.tags        = note.tags();
        record.modified    = note.lastChangeUTC();
        record.format      = note.format();
        record.body        = note.text();
        record.bodyPresent = note.isLoaded();
        record.folderId    = note.folderId();
        record.backendData = note.backendData();
        record.media       = note.media();
        record.syncState = note.backendValue(PendingRevisionBackendKey).toString().isEmpty() ? RemoteCacheRecord::Synced
                                                                                             : RemoteCacheRecord::Stale;
        record.cachedAt  = now;
        records.append(std::move(record));
    }
    QElapsedTimer timer;
    timer.start();
    const auto error      = persistentCache_->replaceRecords(records);
    const auto durationMs = timer.elapsed();
    // Avoid filenames, note titles, content and key material in diagnostics.
    if (durationMs >= 500)
        qWarning() << "XMPP UI thread blocked in encrypted cache write:" << durationMs << "ms for" << records.size()
                   << "notes";
    if (error) {
        reportError(tr("The local note cache could not be written: %1").arg(error.message));
        return;
    }
    cacheAvailable_ = !records.isEmpty();
}

void XmppStorage::startBodyPrefetch(const QStringList &ids)
{
    // Iris media hydration may download large attachments. Do not turn the
    // existing body cache warmer into an implicit download-all-media job.
    if (transportStopped() || (backend_ && backend_->supportsMedia()))
        return;
    for (const auto &id : ids) {
        if (!id.isEmpty() && !bodyPrefetchQueue_.contains(id))
            bodyPrefetchQueue_.append(id);
    }
    prefetchNextBody();
}

void XmppStorage::prefetchNextBody()
{
    if (bodyPrefetchRunning_ || bodyPrefetchQueue_.isEmpty() || transportStopped() || !accessible_)
        return;
    bodyPrefetchRunning_ = true;
    const auto id        = bodyPrefetchQueue_.takeFirst();
    auto      *job       = loadNoteAsync(id, this);
    const auto epoch     = configEpoch_;
    const auto finish    = [this, job, epoch]() {
        job->deleteLater();
        if (epoch != configEpoch_ || transportStopped())
            return;
        bodyPrefetchRunning_ = false;
        QTimer::singleShot(0, this, &XmppStorage::prefetchNextBody);
    };
    connect(job, &StorageJob::finished, this, finish);
    if (job->isFinished())
        finish();
}

} // namespace AnyKeep
