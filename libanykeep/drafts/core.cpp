#include "draftmanager.h"
#include "foldercatalogmanager.h"
#include "operations/controller.h"

#include "private.h"

#include "conflictresolver.h"

#include "filedraftstore.h"
#include "localdatakeystore.h"
#include "localmediastore.h"
#include "notedata.h"
#include "noteeditor.h"
#include "notemanager.h"
#include "notestorage.h"
#include "notetransfercontroller.h"
#include "storagejob.h"
#include "utils.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QTimer>
#include <QtAlgorithms>
#include <QUuid>

namespace AnyKeep {

Q_LOGGING_CATEGORY(logDraftPersistence, "anykeep.persistence.drafts")

namespace DraftManagerPrivate {

    const char *draftStateName(DraftRecord::State state)
    {
        switch (state) {
        case DraftRecord::Editing:
            return "editing";
        case DraftRecord::Ready:
            return "ready";
        case DraftRecord::Publishing:
            return "publishing";
        case DraftRecord::Retry:
            return "retry";
        case DraftRecord::NeedsRouting:
            return "needs-routing";
        case DraftRecord::Deleting:
            return "deleting";
        }
        return "unknown";
    }

    const char *draftOperationName(DraftRecord::Operation operation)
    {
        return operation == DraftRecord::Delete ? "delete" : "publish";
    }

    QString concurrencySummary(const QVariantMap &data)
    {
        QStringList       parts;
        const QStringList keys { QStringLiteral("revision"), QStringLiteral("etag"), QStringLiteral("keep.baseVersion"),
                                 QStringLiteral("originId") };
        for (const auto &key : keys) {
            if (!data.contains(key))
                continue;
            auto value = data.value(key).toString();
            if (value.isEmpty())
                value = QStringLiteral("<set>");
            parts.append(key + QLatin1Char('=') + value);
        }
        return parts.isEmpty() ? QStringLiteral("<none>") : parts.join(QLatin1Char(' '));
    }

} // namespace DraftManagerPrivate

using DraftManagerPrivate::draftOperationName;
using DraftManagerPrivate::draftStateName;

DraftManager::DraftManager(QObject *parent) :
    QObject(parent), conflictResolver_(std::make_unique<CopyConflictResolver>())
{
}

DraftManager::DraftManager(std::unique_ptr<DraftStore> store, QObject *parent) :
    QObject(parent), store_(std::move(store)), conflictResolver_(std::make_unique<CopyConflictResolver>())
{
}
DraftManager::~DraftManager()
{
    qDeleteAll(noteOperations_);
    noteOperations_.clear();
    // NoteEditor releases DraftManager editing leases from its destructor.
    // QObject would normally delete children from its base destructor, after
    // DraftManager members have already been destroyed. Delete canonical live
    // editors here while the session maps are still valid.
    const auto editors = findChildren<NoteEditor *>(QString(), Qt::FindDirectChildrenOnly);
    qDeleteAll(editors);
}

NoteOperationsController *DraftManager::noteOperations(FolderCatalogManager *catalog)
{
    if (auto *existing = noteOperations_.value(catalog))
        return existing;
    auto *operations = new NoteOperationsController(this, catalog, this);
    noteOperations_.insert(catalog, operations);
    // Either dependency can disappear first in injected test/profile contexts.
    // The connection is scoped to the service, so DraftManager destruction
    // cannot leave a callback referencing its destroyed members.
    connect(catalog, &QObject::destroyed, operations, [this, catalog, operations] {
        noteOperations_.remove(catalog);
        delete operations;
    });
    return operations;
}

QString DraftManager::sourceKey(const QString &storageId, const QString &noteId)
{
    if (storageId.isEmpty() || noteId.isEmpty())
        return {};
    return storageId + QChar(0x1f) + noteId;
}

QString DraftManager::sourceKey(const Note &note) { return sourceKey(note.storageId(), note.id()); }

QString DraftManager::draftsStorageId() { return QStringLiteral("anykeep-local-drafts"); }

DraftManager *DraftManager::instance()
{
    static DraftManager *manager = new DraftManager(QCoreApplication::instance());
    return manager;
}

bool DraftManager::initialize(QString *errorText)
{
    if (store_) {
        qCInfo(logDraftPersistence) << "Draft manager already initialized";
        return true;
    }
    QString error;
    auto    key = LocalDataKeyStore::loadOrCreateMasterKey(&error);
    if (key.isEmpty()) {
        lastError_ = error;
        if (errorText)
            *errorText = error;
        return false;
    }
    const QString draftsPath = Utils::anykeepDataDir() + QStringLiteral("/drafts");
    qCInfo(logDraftPersistence) << "Initializing draft store at" << draftsPath;
    store_       = std::make_unique<FileDraftStore>(draftsPath, std::move(key));
    auto records = store_->records();
    if (!records) {
        lastError_ = records.error.message;
        store_.reset();
        if (errorText)
            *errorText = lastError_;
        return false;
    }
    qCInfo(logDraftPersistence) << "Draft store initialized with" << records.value.size() << "records";
    for (const auto &record : records.value) {
        qCInfo(logDraftPersistence) << "Existing draft: id=" << record.id.toString(QUuid::WithoutBraces)
                                    << "operation=" << draftOperationName(record.operation)
                                    << "state=" << draftStateName(record.state) << "storage=" << record.storageId
                                    << "remoteNotePresent=" << !record.remoteNoteId.isEmpty()
                                    << "revision=" << record.revision << "titleLength=" << record.title.size()
                                    << "bodyLength=" << record.body.size() << "lastError=" << record.lastError;
    }
    auto *notes = NoteManager::instance();
    connect(notes, &NoteManager::storageAdded, this,
            [this](NoteStorage::Ptr storage) { observeStorageRemovals(storage.data()); });
    for (const auto &storage : notes->storages(true))
        observeStorageRemovals(storage.data());

    connect(notes, &NoteManager::storageAboutToBeRemoved, this,
            [this](NoteStorage::Ptr storage) { storageAboutToBeRemoved(storage.data()); });
    connect(notes, &NoteManager::storageRemoved, this,
            [this](NoteStorage::Ptr) { QTimer::singleShot(0, this, &DraftManager::publishPending); });
    connect(notes, &NoteManager::storageReady, this,
            [this](NoteStorage::Ptr storage) { storageBecameReady(storage.data()); });
    QTimer::singleShot(0, this, &DraftManager::publishPending);
    return true;
}

void DraftManager::observeStorageRemovals(NoteStorage *storage)
{
    if (!storage || observedRemovalStorages_.contains(storage))
        return;
    observedRemovalStorages_.insert(storage);

    connect(storage, &NoteStorage::noteRemoved, this, [this](const Note &note) {
        if (note.isNull() || note.storageId().isEmpty() || note.id().isEmpty())
            return;
        if (liveDraftIdsForAlias(note.storageId(), note.id()).isEmpty())
            return;

        const auto error = preserveLiveNoteAfterExternalRemoval(note.storageId(), note.id());
        if (error) {
            emit publicationAbandoned(error.message.isEmpty()
                                          ? tr("A note was removed remotely and its local recovery copy could not be saved.")
                                          : error.message);
            return;
        }

        emit recoveryNotice(tr("A note was removed from its storage while open. "
                               "The local editing copy was preserved for recovery."));
    });
    connect(storage, &QObject::destroyed, this, [this, storage] { observedRemovalStorages_.remove(storage); });
}

bool DraftManager::recreateStore(QString *errorText)
{
    if (store_)
        return true;
    const auto change = LocalMediaStore::beginManifestChange();

    const QString   draftsPath = Utils::anykeepDataDir() + QStringLiteral("/drafts");
    const QFileInfo draftsInfo(draftsPath);
    if (draftsInfo.exists()) {
        const QString backupName
            = QStringLiteral("drafts-unrecoverable-%1-%2")
                  .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-hhmmss-zzz")),
                       QUuid::createUuid().toString(QUuid::WithoutBraces));
        QDir parent(draftsInfo.absolutePath());
        if (!parent.rename(draftsInfo.fileName(), backupName)) {
            lastError_ = tr("Failed to preserve the unreadable draft store for recovery.");
            if (errorText)
                *errorText = lastError_;
            return false;
        }
        qCWarning(logDraftPersistence) << "Moved unreadable draft store to" << parent.filePath(backupName);
    }

    lastError_.clear();
    return initialize(errorText);
}

} // namespace AnyKeep
