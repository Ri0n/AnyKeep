#include "backupsnapshotjob.h"
#include "backuprestorepreviewjob.h"
#include "draftmanager.h"
#include "draftstore.h"
#include "notedata.h"
#include "noteeditor.h"
#include "notemanager.h"
#include "notetransfercontroller.h"

#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QtTest>

#include <algorithm>
#include <memory>
#include <utility>

using namespace AnyKeep;

namespace {

// Audit-only access to the exact handler used by the production storage-disable signal.
struct AuditStorageRemoval {
    using type = void (DraftManager::*)(NoteStorage *);
    friend type auditHandler(AuditStorageRemoval);
};
template <typename Tag, typename Tag::type Member> struct AuditMemberAccess {
    friend typename Tag::type auditHandler(Tag) { return Member; }
};
template struct AuditMemberAccess<AuditStorageRemoval, &DraftManager::storageAboutToBeRemoved>;

class MemoryDraftStore final : public DraftStore {
public:
    DraftStoreError write(const DraftRecord &record) override
    {
        if (failWrite_ || (failAfterWrites_ >= 0 && writeCount_ >= failAfterWrites_))
            return { DraftStoreError::Io, QStringLiteral("injected draft write failure") };
        ++writeCount_;
        records_.insert(record.id, record);
        return {};
    }

    DraftStoreResult<DraftRecord> load(const QUuid &id) const override
    {
        const auto record = records_.constFind(id);
        if (record == records_.cend())
            return { {}, { DraftStoreError::NotFound, QStringLiteral("not found") } };
        return { record.value(), {} };
    }

    DraftStoreResult<QList<DraftRecord>> records() const override { return { records_.values(), {} }; }

    DraftStoreError transition(const QUuid &id, DraftRecord::State state) override
    {
        auto record = records_.find(id);
        if (record == records_.end())
            return { DraftStoreError::NotFound, QStringLiteral("not found") };
        record->state = state;
        return {};
    }

    DraftStoreError remove(const QUuid &id) override
    {
        if (failRemoveId_ == id)
            return { DraftStoreError::Io, QStringLiteral("audit injected remove failure") };
        return records_.remove(id) ? DraftStoreError {}
                                   : DraftStoreError { DraftStoreError::NotFound, QStringLiteral("not found") };
    }

    QHash<QUuid, DraftRecord> records_;
    QUuid                     failRemoveId_;
    int                       writeCount_ { 0 };
    bool                      failWrite_ { false };
    int                       failAfterWrites_ { -1 };
};

class TransferStorage final : public NoteStorage {
    Q_OBJECT
public:
    explicit TransferStorage(QString id, QObject *parent = nullptr) : NoteStorage(parent), id_(std::move(id)) {}

    bool                init() override { return true; }
    const QString       systemName() const override { return id_; }
    const QString       name() const override { return id_; }
    QIcon               storageIcon() const override { return {}; }
    QIcon               noteIcon() const override { return {}; }
    bool                isAccessible() const override { return true; }
    QList<Note::Format> availableFormats() const override { return formats_; }
    bool                supportsMedia() const override { return supportsMedia_; }
    bool                supportsFavorite() const override { return supportsFavorite_; }
    bool                supportsDraftSnapshotSave() const override { return supportsDraftSnapshotSave_; }
    QList<Note>         noteList(int limit = 0) override { return limit > 0 ? notes_.mid(0, limit) : notes_; }
    Note                note(const QString &id) override
    {
        for (const auto &candidate : notes_) {
            if (candidate.id() == id)
                return candidate;
        }
        return {};
    }

    Note createNote() override
    {
        if (failCreates_)
            return {};
        Note result(new NoteData(this));
        result.setLastChangeUTC(QDateTime::currentDateTimeUtc());
        return result;
    }

    NoteLoadJob *loadNoteAsync(const QString &id, QObject *owner = nullptr) override
    {
        if (failLoadsSynchronously_) {
            auto *job = new NoteLoadJob(owner ? owner : this);
            job->start();
            job->fail({ StorageError::Network, QStringLiteral("immediate load failure"), true });
            return job;
        }
        if (!failLoads_)
            return NoteStorage::loadNoteAsync(id, owner);
        auto *job = new NoteLoadJob(owner ? owner : this);
        job->start();
        QTimer::singleShot(0, job, [job]() {
            if (!job->isFinished())
                job->fail({ StorageError::Network, QStringLiteral("inconsistent remote snapshot"), true });
        });
        return job;
    }

    NoteSaveJob *saveNoteAsync(const Note &note, QObject *owner = nullptr) override
    {
        if (failSavesSynchronously_) {
            auto *job = new NoteSaveJob(owner ? owner : this);
            job->start();
            job->fail({ StorageError::Network, QStringLiteral("immediate save failure"), true });
            return job;
        }
        if (!delaySaveCompletions_)
            return NoteStorage::saveNoteAsync(note, owner);

        auto *job = new NoteSaveJob(owner ? owner : this);
        job->start();

        auto saved = note;
        if (saved.id().isEmpty())
            saved.setId(QStringLiteral("%1-%2").arg(id_).arg(++nextId_));
        saved.setLastChangeUTC(QDateTime::currentDateTimeUtc());

        bool replaced = false;
        for (auto &candidate : notes_) {
            if (candidate.id() != saved.id())
                continue;
            candidate = saved;
            emit noteModified(saved);
            replaced = true;
            break;
        }
        if (!replaced) {
            notes_.append(saved);
            emit noteAdded(saved);
        }
        ++saveCalls_;
        delayedSaves_.append({ job, saved });
        return job;
    }

    void completeDelayedSaves()
    {
        const auto pending = std::exchange(delayedSaves_, {});
        for (const auto &[job, note] : pending) {
            if (job && !job->isFinished())
                job->complete(note);
        }
    }

    bool saveNote(const Note &note) override
    {
        if (failSaves_)
            return false;
        ++saveCalls_;
        auto saved = note;
        if (saved.id().isEmpty())
            saved.setId(QStringLiteral("%1-%2").arg(id_).arg(++nextId_));
        saved.setLastChangeUTC(QDateTime::currentDateTimeUtc());
        for (auto &candidate : notes_) {
            if (candidate.id() != saved.id())
                continue;
            candidate = saved;
            emit noteModified(saved);
            return true;
        }
        notes_.append(saved);
        emit noteAdded(saved);
        return true;
    }

    NoteRemoveJob *removeNoteAsync(const QString &id, QObject *owner = nullptr) override
    {
        if (failRemovesSynchronously_) {
            auto *job = new NoteRemoveJob(owner ? owner : this);
            job->start();
            job->fail({ StorageError::Network, QStringLiteral("immediate remove failure"), true });
            return job;
        }
        return NoteStorage::removeNoteAsync(id, owner);
    }

    void removeNote(const QString &id) override
    {
        for (qsizetype index = 0; index < notes_.size(); ++index) {
            if (notes_.at(index).id() != id)
                continue;
            const auto removed = notes_.takeAt(index);
            ++removeCalls_;
            emit noteRemoved(removed);
            return;
        }
    }

    Note addStored(const QString &id, const QString &title, const QString &body)
    {
        Note result(new NoteData(this));
        result.setId(id);
        result.setTitle(title);
        result.setText(body, Note::Markdown);
        result.setLastChangeUTC(QDateTime::currentDateTimeUtc());
        notes_.append(result);
        return result;
    }

    QList<Note::Format>                       formats_ { Note::Markdown, Note::PlainText };
    QList<Note>                               notes_;
    bool                                      supportsMedia_ { true };
    bool                                      supportsFavorite_ { false };
    bool                                      supportsDraftSnapshotSave_ { false };
    bool                                      failLoads_ { false };
    bool                                      failLoadsSynchronously_ { false };
    bool                                      failSavesSynchronously_ { false };
    bool                                      failRemovesSynchronously_ { false };
    bool                                      failSaves_ { false };
    bool                                      failCreates_ { false };
    bool                                      delaySaveCompletions_ { false };
    QList<QPair<QPointer<NoteSaveJob>, Note>> delayedSaves_;
    int                                       saveCalls_ { 0 };
    int                                       removeCalls_ { 0 };

private:
    QString id_;
    int     nextId_ { 0 };
};

TransferStorage *registerStorage(std::unique_ptr<TransferStorage> storage)
{
    auto *raw = storage.get();
    NoteManager::instance()->registerStorage(std::move(storage));
    return raw;
}

} // namespace

class DraftManagerTransferTest : public QObject {
    Q_OBJECT

private slots:
    void recoveredCopiesNeverReplaceExistingNotesAndRollbackOnError();
    void restorePreviewDistinguishesIdenticalConflictingMissingAndUnavailable();
    void restorePreviewHonorsLocalIntentsAndCancellation();
    void restorePreviewRequiresAttachmentFingerprints();
    void backupCapturesLiveEditsWithoutPublication();
    void backupReportsFailedLoadsAndSupportsCancellation();
    void publishesDestinationBeforeDeletingSource();
    void spellCheckPreferenceSurvivesDraftPublicationAndTransfer();
    void preservesSourceWhenDestinationPublicationFails();
    void synchronouslyFailedLoadDoesNotStrandDraft();
    void synchronouslyFailedSaveDoesNotStrandDraft();
    void synchronouslyFailedRemovalDoesNotStrandDelete();
    void resumesPublishingDraftForEditing();
    void excludesActiveEditingSessionFromCrashRecovery();
    void prepareForShutdownRequeuesPublishingDraft();
    void backgroundSuspensionDrainsPublicationAndDefersNewWork();
    void exposesPendingPublicationDrafts();
    void publishesFavoriteOnlyChangesForMultipleNotesAndAllowsRemoval();
    void retargetsPublishedDraftWithoutLosingSourceIdentity();
    void retargetBackToSourceCancelsTransferLosslessly();
    void convertsFormatOnlyAtPublicationBoundary();
    void movesUnpublishedDraftWithoutCreatingSourceRemoval();
    void retriesExistingNoteFromDurableSnapshotWhenBodyLoadFails();
    void recoveredEditingDraftPublishesAfterLastViewCloses();
    void missingExistingRemoteIsRoutedAgain();
    void terminalMissingRemoteRetryRecoversAfterReopen();
    void tracksAllSourceLeasesAcrossDistinctDraftIds();
    void queuesDeletionForEveryPostAckTransferIdentity();
    void failedLiveRetargetLeavesDraftAndIdentityUnchanged();
    void reusesDetachedRecoveryModelWhenStorageReturns();
    void closesDetachedRecoveryModelByDurableAlias();
    void recyclePreparationPreservesPostAckSourceCleanup();
    void recycleCancelsPreAckTransferBackToSource();
    void lifecycleViewClosureDoesNotDiscardTransferRecord();
    void externalRemovalCreatesUnroutedRecoveryCopy();
    void externalRemovalOfTransferSourceKeepsDestination();
    void lateAckAfterPreAckTrashRemovesOrphanDestination();
    void lateAckOnSameTargetAdoptsRemoteIdentity();
    void auditRecycleWithoutKnownDraft();
    void auditDeleteFailureLeavesPublishableRecord();
    void auditLateAckPreservesFavorite();
    void lateCreateAckDuringDeleteQueuesOrphan();
    void auditDeletingSurvivesStorageDisable();
};

void DraftManagerTransferTest::recoveredCopiesNeverReplaceExistingNotesAndRollbackOnError()
{
    auto storage = std::make_unique<TransferStorage>(QStringLiteral("recovery-target"));
    storage->supportsFavorite_ = true;
    const auto existing = storage->addStored(QStringLiteral("original-id"), QStringLiteral("Server title"),
                                             QStringLiteral("Server body"));
    auto *raw = registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([raw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });
    auto store = std::make_unique<MemoryDraftStore>();
    auto *memory = store.get();
    DraftManager drafts(std::move(store));

    Note detached(new NoteData(nullptr));
    detached.setId(existing.id());
    detached.setTitle(QStringLiteral("Recovered"));
    detached.setText(QStringLiteral("Recovered body"), Note::Markdown);
    detached.setFavorite(true);
    detached.setBackendValue(QStringLiteral("backend-token"), QStringLiteral("must not be copied"));

    const QList<RecoveredNoteCopy> copies { { detached, raw->systemName() }, { detached, {} } };
    memory->failAfterWrites_ = memory->writeCount_ + 1;
    auto staged = drafts.stageRecoveredCopies(copies);
    QVERIFY(!staged);
    QVERIFY(staged.value.isEmpty());
    QVERIFY(memory->records_.isEmpty());

    memory->failAfterWrites_ = -1;
    staged = drafts.stageRecoveredCopies(copies);
    QVERIFY2(staged, qPrintable(staged.error.message));
    QCOMPARE(staged.value.size(), 2);
    drafts.publishPending();
    QCOMPARE(raw->note(existing.id()).text(), QStringLiteral("Server body"));
    QCOMPARE(raw->noteList().size(), 1);

    const auto record = drafts.pendingDraft(staged.value.first());
    QVERIFY(record);
    QCOMPARE(record.value.state, DraftRecord::Editing);
    QCOMPARE(record.value.storageId, raw->systemName());
    QVERIFY(record.value.remoteNoteId.isEmpty());
    QVERIFY(record.value.removeSourceNoteId.isEmpty());
    QVERIFY(!record.value.backendData.contains(QStringLiteral("backend-token")));

    // Explicit publication uses the normal draft pipeline and creates a new
    // object instead of writing back to the original remote note.
    QVERIFY(!drafts.markReady(record.value.id));
    QTRY_COMPARE(raw->noteList().size(), 2);
    QCOMPARE(raw->note(existing.id()).text(), QStringLiteral("Server body"));
    QTRY_VERIFY(!drafts.pendingDraft(record.value.id));
    QVERIFY(drafts.pendingDraft(staged.value.last()));
}

void DraftManagerTransferTest::publishesFavoriteOnlyChangesForMultipleNotesAndAllowsRemoval()
{
    auto storage               = std::make_unique<TransferStorage>(QStringLiteral("favorite-publication"));
    storage->supportsFavorite_ = true;
    const auto first
        = storage->addStored(QStringLiteral("favorite-note-1"), QStringLiteral("First"), QStringLiteral("First body"));
    const auto second  = storage->addStored(QStringLiteral("favorite-note-2"), QStringLiteral("Second"),
                                            QStringLiteral("Second body"));
    auto      *raw     = registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([raw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });

    DraftManager drafts(std::make_unique<MemoryDraftStore>());

    {
        NoteEditor editor(first, drafts);
        editor.setFavorite(true);
        QVERIFY(editor.isDirty());
        QVERIFY(editor.close());
    }
    QTRY_COMPARE(raw->saveCalls_, 1);
    QTRY_VERIFY(raw->note(first.id()).isFavorite());

    {
        NoteEditor editor(second, drafts);
        editor.setFavorite(true);
        QVERIFY(editor.isDirty());
        QVERIFY(editor.close());
    }
    QTRY_COMPARE(raw->saveCalls_, 2);
    QTRY_VERIFY(raw->note(first.id()).isFavorite());
    QTRY_VERIFY(raw->note(second.id()).isFavorite());

    {
        NoteEditor editor(raw->note(first.id()), drafts);
        editor.setFavorite(false);
        QVERIFY(editor.isDirty());
        QVERIFY(editor.close());
    }
    QTRY_COMPARE(raw->saveCalls_, 3);
    QTRY_VERIFY(!raw->note(first.id()).isFavorite());
    QTRY_VERIFY(raw->note(second.id()).isFavorite());
}

void DraftManagerTransferTest::synchronouslyFailedLoadDoesNotStrandDraft()
{
    auto       storage = std::make_unique<TransferStorage>(QStringLiteral("synchronous-load-failure"));
    const auto note = storage->addStored(QStringLiteral("note"), QStringLiteral("Title"), QStringLiteral("Original"));
    storage->failLoadsSynchronously_ = true;
    auto      *raw                   = registerStorage(std::move(storage));
    const auto cleanup               = qScopeGuard([raw]() {
        if (NoteManager::instance()->storage(raw->systemName()) == raw)
            NoteManager::instance()->unregisterStorage(raw);
    });

    DraftManager drafts(std::make_unique<MemoryDraftStore>());
    {
        NoteEditor editor(note, drafts);
        editor.setText(QStringLiteral("Title\n\nEdited"));
        QVERIFY(editor.close());
    }

    QTRY_VERIFY(drafts.pendingDraftForNote(raw->systemName(), note.id()).value.state == DraftRecord::Retry);
    const auto pending = drafts.pendingDraftForNote(raw->systemName(), note.id());
    QVERIFY(pending);
    QCOMPARE(pending.value.lastError, QStringLiteral("immediate load failure"));
    QCOMPARE(raw->saveCalls_, 0);
}

void DraftManagerTransferTest::synchronouslyFailedSaveDoesNotStrandDraft()
{
    auto       storage = std::make_unique<TransferStorage>(QStringLiteral("synchronous-save-failure"));
    const auto note = storage->addStored(QStringLiteral("note"), QStringLiteral("Title"), QStringLiteral("Original"));
    storage->failSavesSynchronously_ = true;
    auto      *raw                   = registerStorage(std::move(storage));
    const auto cleanup               = qScopeGuard([raw]() {
        if (NoteManager::instance()->storage(raw->systemName()) == raw)
            NoteManager::instance()->unregisterStorage(raw);
    });

    DraftManager drafts(std::make_unique<MemoryDraftStore>());
    {
        NoteEditor editor(note, drafts);
        editor.setText(QStringLiteral("Title\n\nEdited"));
        QVERIFY(editor.close());
    }

    QTRY_VERIFY(drafts.pendingDraftForNote(raw->systemName(), note.id()).value.state == DraftRecord::Retry);
    const auto pending = drafts.pendingDraftForNote(raw->systemName(), note.id());
    QVERIFY(pending);
    QCOMPARE(pending.value.lastError, QStringLiteral("immediate save failure"));
    QCOMPARE(raw->saveCalls_, 0);
}

void DraftManagerTransferTest::synchronouslyFailedRemovalDoesNotStrandDelete()
{
    auto       storage = std::make_unique<TransferStorage>(QStringLiteral("synchronous-remove-failure"));
    const auto note = storage->addStored(QStringLiteral("note"), QStringLiteral("Title"), QStringLiteral("Original"));
    storage->failRemovesSynchronously_ = true;
    auto      *raw                     = registerStorage(std::move(storage));
    const auto cleanup                 = qScopeGuard([raw]() {
        if (NoteManager::instance()->storage(raw->systemName()) == raw)
            NoteManager::instance()->unregisterStorage(raw);
    });

    auto         store    = std::make_unique<MemoryDraftStore>();
    auto        *storeRaw = store.get();
    DraftManager drafts(std::move(store));
    QVERIFY(!drafts.queueRemoval(raw->systemName(), note.id()));
    drafts.publishPending();

    const auto deletionRetried = [storeRaw]() {
        const auto records = storeRaw->records();
        return records && std::any_of(records.value.cbegin(), records.value.cend(), [](const DraftRecord &record) {
                   return record.operation == DraftRecord::Delete && record.state == DraftRecord::Retry;
               });
    };
    QTRY_VERIFY(deletionRetried());
    QCOMPARE(raw->removeCalls_, 0);
}

void DraftManagerTransferTest::restorePreviewDistinguishesIdenticalConflictingMissingAndUnavailable()
{
    TransferStorage storage(QStringLiteral("restore-origin"));
    TransferStorage unavailable(QStringLiteral("restore-unavailable"));
    unavailable.failLoadsSynchronously_ = true;
    storage.addStored(QStringLiteral("same"), QStringLiteral("Title"), QStringLiteral("Same"));
    storage.addStored(QStringLiteral("different"), QStringLiteral("Title"), QStringLiteral("Current"));
    auto memory = std::make_unique<MemoryDraftStore>();
    auto *data = memory.get();
    DraftManager drafts(std::move(memory));
    const auto snapshot = [](const QString &body) {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(body, Note::Markdown);
        note.setLastChangeUTC(QDateTime::currentDateTimeUtc());
        return note;
    };
    PortableBackupStorage group;
    group.storageId = storage.systemName();
    group.notes = { { snapshot(QStringLiteral("Same")), QStringLiteral("same"), {} },
                    { snapshot(QStringLiteral("Backup")), QStringLiteral("different"), {} },
                    { snapshot(QStringLiteral("Missing")), QStringLiteral("missing"), {} } };
    PortableBackupStorage failed;
    failed.storageId = unavailable.systemName();
    failed.notes = { { snapshot(QStringLiteral("Unavailable")), QStringLiteral("id"), {} } };
    PortableBackupStorage missing;
    missing.storageId = QStringLiteral("not-configured");
    missing.notes = { { snapshot(QStringLiteral("Provider missing")), QStringLiteral("id"), {} } };
    PortableBackupStorage local;
    local.storageId = DraftManager::draftsStorageId();
    PortableBackupDraftInfo origin;
    origin.id = QUuid::createUuid();
    origin.storageId = storage.systemName();
    origin.noteId = QStringLiteral("different");
    local.drafts.append(origin);
    local.notes.append({ snapshot(QStringLiteral("Unsaved version")), origin.noteId, origin.id });

    const QMap<QString, NoteStorage::Ptr> providers { { storage.systemName(), &storage },
                                                     { unavailable.systemName(), &unavailable } };
    auto *job = BackupRestorePreviewJob::compare({ group, failed, missing, local }, providers, drafts, {}, this);
    QTRY_VERIFY(job->isFinished());
    QCOMPARE(job->state(), StorageJob::Succeeded);
    const auto &result = job->result();
    QCOMPARE(result.size(), 6);
    QCOMPARE(result[0].status, BackupRestoreDecision::Identical);
    QCOMPARE(result[1].status, BackupRestoreDecision::Conflict);
    QCOMPARE(result[1].resolution.action, ConflictResolution::CreateCopy);
    QVERIFY(!result[1].resolution.copyTitle.isEmpty());
    QCOMPARE(result[2].status, BackupRestoreDecision::NoteMissing);
    QCOMPARE(result[3].status, BackupRestoreDecision::Unavailable);
    QCOMPARE(result[4].status, BackupRestoreDecision::ProviderMissing);
    QCOMPARE(result[5].status, BackupRestoreDecision::Conflict);
    QCOMPARE(result[5].originStorageId, storage.systemName());
    QCOMPARE(result[5].originNoteId, origin.noteId);
    QCOMPARE(data->writeCount_, 0);
    QCOMPARE(storage.saveCalls_, 0);
    QCOMPARE(storage.removeCalls_, 0);
    delete job;
}

void DraftManagerTransferTest::restorePreviewRequiresAttachmentFingerprints()
{
    TransferStorage storage(QStringLiteral("restore-media"));
    MediaReference reference;
    reference.id = QUuid::createUuid();
    reference.portableName = QStringLiteral("image.png");
    reference.originalName = reference.portableName;
    reference.mediaType = QStringLiteral("image/png");
    reference.size = 10;
    reference.checksum = QByteArray(32, 'a');
    const auto body = QStringLiteral("![Image](%1)").arg(reference.uri());
    storage.addStored(QStringLiteral("note"), QStringLiteral("Title"), body);
    storage.notes_.last().setMedia({ reference });
    DraftManager drafts(std::make_unique<MemoryDraftStore>());
    Note snapshot(new NoteData(nullptr));
    snapshot.setTitle(QStringLiteral("Title"));
    auto recovered = reference;
    recovered.portableName = QStringLiteral("image (2).png");
    snapshot.setText(QStringLiteral("![Image](%1)").arg(recovered.uri()), Note::Markdown);
    snapshot.setMedia({ recovered });
    PortableBackupStorage group;
    group.storageId = storage.systemName();
    group.notes.append({ snapshot, QStringLiteral("note"), {} });
    const QMap<QString, NoteStorage::Ptr> providers { { storage.systemName(), &storage } };
    const auto compare = [&]() {
        return BackupRestorePreviewJob::compare({ group }, providers, drafts, {}, this);
    };
    auto *job = compare();
    QTRY_VERIFY(job->isFinished());
    QCOMPARE(job->result().first().status, BackupRestoreDecision::Identical);
    delete job;
    reference.checksum.clear();
    storage.notes_.last().setMedia({ reference });
    job = compare();
    QTRY_VERIFY(job->isFinished());
    QCOMPARE(job->result().first().status, BackupRestoreDecision::Conflict);
    delete job;
    reference.checksum = QByteArray(32, 'b');
    storage.notes_.last().setMedia({ reference });
    job = compare();
    QTRY_VERIFY(job->isFinished());
    QCOMPARE(job->result().first().status, BackupRestoreDecision::Conflict);
    delete job;
}

void DraftManagerTransferTest::restorePreviewHonorsLocalIntentsAndCancellation()
{
    TransferStorage storage(QStringLiteral("restore-local-intent"));
    const auto original = storage.addStored(QStringLiteral("original"), QStringLiteral("Title"),
                                             QStringLiteral("Body"));
    auto memory = std::make_unique<MemoryDraftStore>();
    auto *data = memory.get();
    DraftRecord removal;
    removal.id = QUuid::createUuid();
    removal.operation = DraftRecord::Delete;
    removal.storageId = storage.systemName();
    removal.remoteNoteId = original.id();
    data->records_.insert(removal.id, removal);
    DraftManager drafts(std::move(memory));

    Note snapshot(new NoteData(nullptr));
    snapshot.setTitle(original.title());
    snapshot.setText(original.text(), original.format());
    snapshot.setLastChangeUTC(original.lastChangeUTC());
    PortableBackupStorage group;
    group.storageId = storage.systemName();
    group.notes.append({ snapshot, original.id(), {} });
    const QMap<QString, NoteStorage::Ptr> providers { { storage.systemName(), &storage } };
    auto *job = BackupRestorePreviewJob::compare({ group }, providers, drafts, {}, this);
    QTRY_VERIFY(job->isFinished());
    QCOMPARE(job->state(), StorageJob::Succeeded);
    QCOMPARE(job->result().first().status, BackupRestoreDecision::Conflict);
    QCOMPARE(data->writeCount_, 0);
    QCOMPARE(data->records_.size(), 1);
    QCOMPARE(storage.removeCalls_, 0);
    delete job;

    auto *cancelled = BackupRestorePreviewJob::compare({ group }, providers, drafts, {}, this);
    cancelled->cancel();
    QCOMPARE(cancelled->state(), StorageJob::Cancelled);
    QCoreApplication::processEvents();
    QCOMPARE(data->writeCount_, 0);
    delete cancelled;
}

void DraftManagerTransferTest::backupCapturesLiveEditsWithoutPublication()
{
    TransferStorage storage(QStringLiteral("backup-source"));
    const auto original = storage.addStored(QStringLiteral("original"), QStringLiteral("Title"),
                                            QStringLiteral("Published body"));
    auto store = std::make_unique<MemoryDraftStore>();
    auto *data = store.get();
    DraftRecord pendingDelete;
    pendingDelete.id = QUuid::createUuid();
    pendingDelete.operation = DraftRecord::Delete;
    pendingDelete.state = DraftRecord::Ready;
    pendingDelete.storageId = storage.systemName();
    pendingDelete.remoteNoteId = QStringLiteral("deleted-note");
    data->records_.insert(pendingDelete.id, pendingDelete);
    DraftManager drafts(std::move(store));

    auto *editor = drafts.acquireEditor(original);
    QVERIFY(editor);
    editor->setText(QStringLiteral("Title\n\nUnsaved body"));
    QVERIFY(editor->isDirty());
    const Note expected = editor->note();
    const auto writesBefore = data->writeCount_;
    const QMap<QString, NoteStorage::Ptr> providers { { storage.systemName(), &storage } };

    const auto records = drafts.backupRecords();
    QVERIFY(records);
    QCOMPARE(records.value.size(), 2);
    QCOMPARE(data->writeCount_, writesBefore);
    QVERIFY(editor->isDirty());

    auto *job = BackupSnapshotJob::collect(providers, drafts, {}, this);
    QTRY_VERIFY(job->isFinished());
    QCOMPARE(job->state(), StorageJob::Succeeded);
    const auto &snapshot = job->result();
    QCOMPARE(snapshot.storages.size(), 2);
    const auto &source = snapshot.storages.first();
    QVERIFY(source.complete);
    QCOMPARE(source.notes.size(), 1);
    QCOMPARE(source.notes.first().snapshot.text(), original.text());
    QVERIFY(source.notes.first().snapshot.storage() == nullptr);

    const auto &draftGroup = snapshot.storages.last();
    QCOMPARE(draftGroup.storageId, DraftManager::draftsStorageId());
    QCOMPARE(draftGroup.notes.size(), 1);
    QCOMPARE(draftGroup.notes.first().draftId, editor->draftId());
    QCOMPARE(draftGroup.notes.first().snapshot.text(), expected.text());
    QCOMPARE(draftGroup.drafts.size(), 2);
    const auto deletion = std::find_if(draftGroup.drafts.cbegin(), draftGroup.drafts.cend(),
                                      [&pendingDelete](const auto &info) { return info.id == pendingDelete.id; });
    QVERIFY(deletion != draftGroup.drafts.cend());
    QCOMPARE(deletion->operation, DraftRecord::Delete);
    QCOMPARE(deletion->noteId, pendingDelete.remoteNoteId);
    QCOMPARE(data->writeCount_, writesBefore);
    QCOMPARE(storage.saveCalls_, 0);
    QCOMPARE(storage.removeCalls_, 0);
    QVERIFY(editor->isDirty());
    delete job;
}

void DraftManagerTransferTest::backupReportsFailedLoadsAndSupportsCancellation()
{
    TransferStorage storage(QStringLiteral("failed-backup-source"));
    storage.addStored(QStringLiteral("one"), QStringLiteral("Cached note"), QStringLiteral("Cached body"));
    storage.failLoadsSynchronously_ = true;
    DraftManager drafts(std::make_unique<MemoryDraftStore>());
    const QMap<QString, NoteStorage::Ptr> providers { { storage.systemName(), &storage } };

    auto *job = BackupSnapshotJob::collect(providers, drafts, {}, this);
    QTRY_VERIFY(job->isFinished());
    QCOMPARE(job->state(), StorageJob::Succeeded);
    const auto &source = job->result().storages.first();
    QVERIFY(!source.complete);
    QCOMPARE(source.omittedNoteIds, QStringList { QStringLiteral("one") });
    QCOMPARE(source.notes.size(), 1); // retain readable cached body
    QCOMPARE(source.notes.first().snapshot.text(), QStringLiteral("Cached body"));
    delete job;

    auto *cancelled = BackupSnapshotJob::collect(providers, drafts, {}, this);
    cancelled->cancel();
    QCOMPARE(cancelled->state(), StorageJob::Cancelled);
    QCoreApplication::processEvents();
    QCOMPARE(cancelled->state(), StorageJob::Cancelled);
    QVERIFY(cancelled->result().storages.first().notes.isEmpty());
    delete cancelled;
}

void DraftManagerTransferTest::spellCheckPreferenceSurvivesDraftPublicationAndTransfer()
{
    const auto oldOrganization = QCoreApplication::organizationName();
    const auto oldDomain = QCoreApplication::organizationDomain();
    const auto testOrganization = QStringLiteral("anykeep-spellcheck-publication-test-")
        + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QCoreApplication::setOrganizationName(testOrganization);
    QCoreApplication::setOrganizationDomain(testOrganization + QStringLiteral(".invalid"));
    const auto settingsCleanup = qScopeGuard([&] {
        QSettings().clear();
        QCoreApplication::setOrganizationName(oldOrganization);
        QCoreApplication::setOrganizationDomain(oldDomain);
    });

    auto *source = registerStorage(std::make_unique<TransferStorage>(QStringLiteral("spellcheck-source")));
    auto *destination = registerStorage(std::make_unique<TransferStorage>(QStringLiteral("spellcheck-destination")));
    const auto cleanup = qScopeGuard([source, destination]() {
        NoteManager::instance()->unregisterStorage(source);
        NoteManager::instance()->unregisterStorage(destination);
    });
    DraftManager drafts(std::make_unique<MemoryDraftStore>());
    QSignalSpy published(&drafts, &DraftManager::draftPublished);

    QUuid draftId;
    {
        auto note = source->createNote();
        note.setText(QString(), Note::Markdown);
        NoteEditor editor(note, drafts);
        editor.setText(QStringLiteral("Title\n\nBody"));
        editor.setSpellCheckEnabled(false);
        QVERIFY(editor.save());
        draftId = editor.draftId();
        // Emulate reopening an editing draft before it is published.
    }
    {
        NoteEditor resumed(source->createNote(), drafts, draftId);
        QVERIFY(!resumed.spellCheckEnabled());
        QVERIFY(resumed.close());
    }

    QTRY_COMPARE(published.count(), 1);
    QCOMPARE(source->notes_.size(), 1);
    const auto note = source->notes_.constFirst();
    {
        NoteEditor reopened(note, drafts);
        QVERIFY(!reopened.spellCheckEnabled());
        QVERIFY(reopened.close());
    }

    // Moving a published note from the manager does not require an open editor.
    const auto error = drafts.stageTransfer(note, destination->systemName(), {});
    QVERIFY2(!error, qPrintable(error.message));
    QTRY_COMPARE(published.count(), 2);
    QCOMPARE(destination->notes_.size(), 1);
    NoteEditor moved(destination->notes_.constFirst(), drafts);
    QVERIFY(!moved.spellCheckEnabled());
    moved.setSpellCheckEnabled(true);
    QVERIFY(!moved.isDirty());
    QVERIFY(moved.close());
}

void DraftManagerTransferTest::publishesDestinationBeforeDeletingSource()
{
    auto sourceStorage = std::make_unique<TransferStorage>(QStringLiteral("transfer-source"));
    auto source
        = sourceStorage->addStored(QStringLiteral("source-note"), QStringLiteral("Source"), QStringLiteral("Body"));
    source.setBackendValue(QStringLiteral("etag"), QStringLiteral("source-etag"));
    auto      *sourceRaw          = registerStorage(std::move(sourceStorage));
    auto       destinationStorage = std::make_unique<TransferStorage>(QStringLiteral("transfer-destination"));
    auto      *destinationRaw     = registerStorage(std::move(destinationStorage));
    const auto cleanup            = qScopeGuard([sourceRaw, destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(sourceRaw->systemName()) == sourceRaw)
            manager->unregisterStorage(sourceRaw);
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
    });

    auto         store = std::make_unique<MemoryDraftStore>();
    auto        *data  = store.get();
    DraftManager drafts(std::move(store));
    QSignalSpy   published(&drafts, &DraftManager::draftPublished);
    const auto   folder = QUuid::createUuid();
    QUuid        draftId;
    data->failWrite_ = true;
    QCOMPARE(drafts.stageTransfer(source, destinationRaw->systemName(), folder, &draftId).code, DraftStoreError::Io);
    QVERIFY(draftId.isNull());
    QVERIFY(data->records_.isEmpty());
    data->failWrite_ = false;

    const auto error = drafts.stageTransfer(source, destinationRaw->systemName(), folder, &draftId);
    QVERIFY2(!error, qPrintable(error.message));
    QCOMPARE(data->writeCount_, 1);
    QVERIFY(!draftId.isNull());
    QVERIFY(drafts.hasPendingTransferFrom(sourceRaw->systemName(), source.id()));

    const auto staged = data->records_.value(draftId);
    QCOMPARE(staged.state, DraftRecord::Ready);
    QCOMPARE(staged.removeSourceStorageId, sourceRaw->systemName());
    QCOMPARE(staged.removeSourceNoteId, source.id());
    QCOMPARE(staged.backendData, source.backendData());
    QCOMPARE(staged.folderId, folder);

    QTRY_COMPARE(published.count(), 1);
    QCOMPARE(destinationRaw->notes_.size(), 1);
    QCOMPARE(destinationRaw->notes_.constFirst().title(), source.title());
    QCOMPARE(destinationRaw->notes_.constFirst().text(), source.text());
    QCOMPARE(destinationRaw->notes_.constFirst().folderId(), folder);
    QVERIFY(!destinationRaw->notes_.constFirst().backendData().contains(QStringLiteral("etag")));
    QTRY_VERIFY(sourceRaw->note(source.id()).isNull());
    QTRY_COMPARE(sourceRaw->removeCalls_, 1);
    QTRY_VERIFY(data->records_.isEmpty());
}

void DraftManagerTransferTest::preservesSourceWhenDestinationPublicationFails()
{
    auto       sourceStorage = std::make_unique<TransferStorage>(QStringLiteral("transfer-failure-source"));
    const auto source
        = sourceStorage->addStored(QStringLiteral("source-note"), QStringLiteral("Source"), QStringLiteral("Body"));
    auto *sourceRaw                = registerStorage(std::move(sourceStorage));
    auto  destinationStorage       = std::make_unique<TransferStorage>(QStringLiteral("transfer-failure-destination"));
    destinationStorage->failSaves_ = true;
    auto      *destinationRaw      = registerStorage(std::move(destinationStorage));
    const auto cleanup             = qScopeGuard([sourceRaw, destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(sourceRaw->systemName()) == sourceRaw)
            manager->unregisterStorage(sourceRaw);
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
    });

    auto         store = std::make_unique<MemoryDraftStore>();
    auto        *data  = store.get();
    DraftManager drafts(std::move(store));
    QUuid        draftId;
    QTest::ignoreMessage(
        QtWarningMsg,
        QRegularExpression(QStringLiteral(".*Draft publication job failed.*transfer-failure-destination.*")));
    QTest::ignoreMessage(
        QtWarningMsg,
        QRegularExpression(QStringLiteral(".*Draft publication retry/failure.*transfer-failure-destination.*")));
    const auto error = drafts.stageTransfer(source, destinationRaw->systemName(), {}, &draftId);
    QVERIFY2(!error, qPrintable(error.message));

    QTRY_VERIFY(data->records_.contains(draftId));
    QTRY_COMPARE(data->records_.value(draftId).state, DraftRecord::Retry);
    QVERIFY(!sourceRaw->note(source.id()).isNull());
    QCOMPARE(sourceRaw->removeCalls_, 0);
    QCOMPARE(destinationRaw->notes_.size(), 0);
}

void DraftManagerTransferTest::resumesPublishingDraftForEditing()
{
    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id        = QUuid::createUuid();
    record.operation = DraftRecord::Publish;
    record.state     = DraftRecord::Publishing;
    record.storageId = QStringLiteral("resume-storage");
    record.retryAt   = QDateTime::currentDateTimeUtc().addSecs(60);
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    const auto   resumed = drafts.resumeEditingDraft(record.id);
    QVERIFY2(resumed, qPrintable(resumed.error.message));
    QCOMPARE(resumed.value.state, DraftRecord::Editing);
    QVERIFY(!resumed.value.retryAt.isValid());
    QCOMPARE(data->records_.value(record.id).state, DraftRecord::Editing);
    QCOMPARE(drafts.recoverableDrafts().size(), 1);
    QCOMPARE(drafts.recoverableDrafts().constFirst().id, record.id);
}

void DraftManagerTransferTest::excludesActiveEditingSessionFromCrashRecovery()
{
    TransferStorage storage(QStringLiteral("delayed-storage"));
    const auto      note
        = storage.addStored(QStringLiteral("open-note"), QStringLiteral("Open note"), QStringLiteral("Body"));
    DraftManager drafts(std::make_unique<MemoryDraftStore>());

    const auto draftId = drafts.acquireEditingSession(note);
    QVERIFY(!draftId.isNull());
    const auto saved = drafts.saveEditing(draftId, note, note.title(), note.text(), note.format());
    QVERIFY2(!saved, qPrintable(saved.message));

    QVERIFY(drafts.recoverableDrafts().isEmpty());

    QVERIFY(drafts.releaseEditingSession(draftId));
    const auto recoverable = drafts.recoverableDrafts();
    QCOMPARE(recoverable.size(), 1);
    QCOMPARE(recoverable.constFirst().id, draftId);
}

void DraftManagerTransferTest::prepareForShutdownRequeuesPublishingDraft()
{
    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id           = QUuid::createUuid();
    record.operation    = DraftRecord::Publish;
    record.state        = DraftRecord::Publishing;
    record.storageId    = QStringLiteral("xmpp-pubsub");
    record.remoteNoteId = QStringLiteral("remote-note");
    record.lastError    = QStringLiteral("old error");
    record.retryAt      = QDateTime::currentDateTimeUtc().addSecs(60);
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    QSignalSpy   changed(&drafts, &DraftManager::draftsChanged);
    drafts.prepareForShutdown();

    const auto preserved = data->records_.value(record.id);
    QCOMPARE(preserved.state, DraftRecord::Ready);
    QCOMPARE(preserved.storageId, record.storageId);
    QCOMPARE(preserved.remoteNoteId, record.remoteNoteId);
    QVERIFY(preserved.lastError.isEmpty());
    QVERIFY(!preserved.retryAt.isValid());
    QCOMPARE(changed.count(), 1);
}

void DraftManagerTransferTest::exposesPendingPublicationDrafts()
{
    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord local;
    local.id        = QUuid::createUuid();
    local.operation = DraftRecord::Publish;
    local.state     = DraftRecord::Retry;
    local.storageId = QStringLiteral("xmpp-pubsub");
    local.title     = QStringLiteral("Local draft");
    local.lastError = QStringLiteral("Permanent upload failure");
    data->records_.insert(local.id, local);

    DraftRecord edit  = local;
    edit.id           = QUuid::createUuid();
    edit.remoteNoteId = QStringLiteral("published-note");
    edit.title        = QStringLiteral("Pending edit");
    data->records_.insert(edit.id, edit);

    DraftRecord deletion = edit;
    deletion.id          = QUuid::createUuid();
    deletion.operation   = DraftRecord::Delete;
    data->records_.insert(deletion.id, deletion);

    DraftManager drafts(std::move(store));
    const auto   pending = drafts.pendingDrafts();
    QCOMPARE(pending.size(), 2);
    QVERIFY(std::any_of(pending.cbegin(), pending.cend(),
                        [&](const DraftRecord &record) { return record.id == local.id; }));
    QVERIFY(
        std::any_of(pending.cbegin(), pending.cend(), [&](const DraftRecord &record) { return record.id == edit.id; }));

    const auto found = drafts.pendingDraftForNote(edit.storageId, edit.remoteNoteId);
    QVERIFY(found);
    QCOMPARE(found.value.id, edit.id);
}

void DraftManagerTransferTest::retargetsPublishedDraftWithoutLosingSourceIdentity()
{
    auto       destinationStorage = std::make_unique<TransferStorage>(QStringLiteral("retarget-destination"));
    auto      *destinationRaw     = registerStorage(std::move(destinationStorage));
    const auto cleanup            = qScopeGuard([destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
    });

    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id           = QUuid::createUuid();
    record.operation    = DraftRecord::Publish;
    record.state        = DraftRecord::Retry;
    record.storageId    = QStringLiteral("retarget-source");
    record.remoteNoteId = QStringLiteral("source-note");
    record.title        = QStringLiteral("Pending edit");
    record.body         = QStringLiteral("Body");
    record.format       = Note::Markdown;
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    const auto   error = drafts.moveDraft(record.id, destinationRaw->systemName());
    QVERIFY2(!error, qPrintable(error.message));

    const auto moved = data->records_.value(record.id);
    QCOMPARE(moved.storageId, destinationRaw->systemName());
    QVERIFY(moved.remoteNoteId.isEmpty());
    QCOMPARE(moved.removeSourceStorageId, record.storageId);
    QCOMPARE(moved.removeSourceNoteId, record.remoteNoteId);
    QCOMPARE(moved.state, DraftRecord::Ready);
    QVERIFY(moved.lastError.isEmpty());
    QVERIFY(!moved.retryAt.isValid());
}

void DraftManagerTransferTest::retargetBackToSourceCancelsTransferLosslessly()
{
    auto  sourceStorage          = std::make_unique<TransferStorage>(QStringLiteral("retarget-source"));
    auto *sourceRaw              = registerStorage(std::move(sourceStorage));
    auto  destinationStorage     = std::make_unique<TransferStorage>(QStringLiteral("retarget-plain"));
    destinationStorage->formats_ = { Note::PlainText };
    auto      *destinationRaw    = registerStorage(std::move(destinationStorage));
    const auto cleanup           = qScopeGuard([sourceRaw, destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
        if (manager->storage(sourceRaw->systemName()) == sourceRaw)
            manager->unregisterStorage(sourceRaw);
    });

    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id           = QUuid::createUuid();
    record.operation    = DraftRecord::Publish;
    record.state        = DraftRecord::Retry;
    record.storageId    = sourceRaw->systemName();
    record.remoteNoteId = QStringLiteral("source-note");
    record.title        = QStringLiteral("# Canonical title");
    record.body         = QStringLiteral("**Canonical** body");
    record.format       = Note::Markdown;
    record.backendData.insert(QStringLiteral("etag"), QStringLiteral("source-etag"));
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    auto         error = drafts.moveDraft(record.id, destinationRaw->systemName());
    QVERIFY2(!error, qPrintable(error.message));

    auto moved = data->records_.value(record.id);
    QCOMPARE(moved.storageId, destinationRaw->systemName());
    QVERIFY(moved.remoteNoteId.isEmpty());
    QCOMPARE(moved.removeSourceStorageId, sourceRaw->systemName());
    QCOMPARE(moved.removeSourceNoteId, record.remoteNoteId);
    QCOMPARE(moved.backendData, record.backendData);
    QCOMPARE(moved.title, record.title);
    QCOMPARE(moved.body, record.body);
    QCOMPARE(moved.format, Note::Markdown);

    error = drafts.moveDraft(record.id, sourceRaw->systemName());
    QVERIFY2(!error, qPrintable(error.message));

    const auto restored = data->records_.value(record.id);
    QCOMPARE(restored.storageId, sourceRaw->systemName());
    QCOMPARE(restored.remoteNoteId, record.remoteNoteId);
    QVERIFY(restored.removeSourceStorageId.isEmpty());
    QVERIFY(restored.removeSourceNoteId.isEmpty());
    QCOMPARE(restored.backendData, record.backendData);
    QCOMPARE(restored.title, record.title);
    QCOMPARE(restored.body, record.body);
    QCOMPARE(restored.format, Note::Markdown);
}

void DraftManagerTransferTest::convertsFormatOnlyAtPublicationBoundary()
{
    auto       sourceStorage = std::make_unique<TransferStorage>(QStringLiteral("format-source"));
    const auto source        = sourceStorage->addStored(QStringLiteral("source-note"), QStringLiteral("Title"),
                                                        QStringLiteral("**Bold** body"));
    auto      *sourceRaw     = registerStorage(std::move(sourceStorage));

    auto destinationStorage      = std::make_unique<TransferStorage>(QStringLiteral("format-destination"));
    destinationStorage->formats_ = { Note::PlainText };
    auto      *destinationRaw    = registerStorage(std::move(destinationStorage));
    const auto cleanup           = qScopeGuard([sourceRaw, destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
        if (manager->storage(sourceRaw->systemName()) == sourceRaw)
            manager->unregisterStorage(sourceRaw);
    });

    auto         store = std::make_unique<MemoryDraftStore>();
    auto        *data  = store.get();
    DraftManager drafts(std::move(store));
    QUuid        draftId;
    const auto   error = drafts.stageTransfer(source, destinationRaw->systemName(), {}, &draftId);
    QVERIFY2(!error, qPrintable(error.message));

    const auto staged = data->records_.value(draftId);
    QCOMPARE(staged.title, source.title());
    QCOMPARE(staged.body, source.text());
    QCOMPARE(staged.format, Note::Markdown);

    QTRY_COMPARE(destinationRaw->notes_.size(), 1);
    const auto published = destinationRaw->notes_.constFirst();
    QCOMPARE(published.format(), Note::PlainText);
    QCOMPARE(published.title(),
             NoteTransferController::convertTextFormat(source.title(), Note::Markdown, Note::PlainText));
    QCOMPARE(published.text(),
             NoteTransferController::convertTextFormat(source.text(), Note::Markdown, Note::PlainText));
    QTRY_VERIFY(sourceRaw->note(source.id()).isNull());
}

void DraftManagerTransferTest::movesUnpublishedDraftWithoutCreatingSourceRemoval()
{
    auto       destinationStorage = std::make_unique<TransferStorage>(QStringLiteral("unpublished-destination"));
    auto      *destinationRaw     = registerStorage(std::move(destinationStorage));
    const auto cleanup            = qScopeGuard([destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
    });

    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id        = QUuid::createUuid();
    record.operation = DraftRecord::Publish;
    record.state     = DraftRecord::Ready;
    record.storageId = QStringLiteral("old-publication-target");
    record.title     = QStringLiteral("Never published");
    record.body      = QStringLiteral("Body");
    record.format    = Note::Markdown;
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    const auto   error = drafts.moveDraft(record.id, destinationRaw->systemName());
    QVERIFY2(!error, qPrintable(error.message));

    const auto moved = data->records_.value(record.id);
    QCOMPARE(moved.storageId, destinationRaw->systemName());
    QVERIFY(moved.remoteNoteId.isEmpty());
    QVERIFY(moved.removeSourceStorageId.isEmpty());
    QVERIFY(moved.removeSourceNoteId.isEmpty());
    QCOMPARE(moved.state, DraftRecord::Ready);
}

void DraftManagerTransferTest::retriesExistingNoteFromDurableSnapshotWhenBodyLoadFails()
{
    auto storage                        = std::make_unique<TransferStorage>(QStringLiteral("snapshot-recovery"));
    storage->supportsDraftSnapshotSave_ = true;
    storage->failLoads_                 = true;
    auto      *raw                      = registerStorage(std::move(storage));
    const auto cleanup                  = qScopeGuard([raw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });

    raw->addStored(QStringLiteral("note"), QStringLiteral("Old title"), QStringLiteral("Old body"));

    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id           = QUuid::createUuid();
    record.operation    = DraftRecord::Publish;
    record.state        = DraftRecord::Ready;
    record.storageId    = raw->systemName();
    record.remoteNoteId = QStringLiteral("note");
    record.title        = QStringLiteral("Recovered title");
    record.body         = QStringLiteral("Recovered body");
    record.format       = Note::Markdown;
    record.backendData.insert(QStringLiteral("revision"), QStringLiteral("base-revision"));
    record.revision  = 3;
    record.updatedAt = QDateTime::currentDateTimeUtc();
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    drafts.publishPending();

    QTRY_COMPARE(raw->saveCalls_, 1);
    QTRY_VERIFY(data->records_.isEmpty());
    const auto recovered = raw->note(QStringLiteral("note"));
    QCOMPARE(recovered.title(), record.title);
    QCOMPARE(recovered.text(), record.body);
    QCOMPARE(recovered.backendValue(QStringLiteral("revision")).toString(), QStringLiteral("base-revision"));
}

void DraftManagerTransferTest::recoveredEditingDraftPublishesAfterLastViewCloses()
{
    auto storage                        = std::make_unique<TransferStorage>(QStringLiteral("recovered-editing"));
    storage->supportsDraftSnapshotSave_ = true;
    storage->failLoads_                 = true;
    auto      *raw                      = registerStorage(std::move(storage));
    const auto cleanup                  = qScopeGuard([raw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });

    raw->addStored(QStringLiteral("note"), QStringLiteral("Broken remote title"), QStringLiteral("Broken remote body"));

    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id           = QUuid::createUuid();
    record.operation    = DraftRecord::Publish;
    record.state        = DraftRecord::Editing;
    record.storageId    = raw->systemName();
    record.remoteNoteId = QStringLiteral("note");
    record.title        = QStringLiteral("Recovered title");
    record.body         = QStringLiteral("Recovered body");
    record.format       = Note::Markdown;
    record.backendData.insert(QStringLiteral("revision"), QStringLiteral("base-revision"));
    record.revision  = 3;
    record.updatedAt = QDateTime::currentDateTimeUtc();
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    const auto   resumed = drafts.resumeNoteForEditingDraft(record.id);
    QVERIFY2(resumed, qPrintable(resumed.error.message));

    auto *editor = drafts.acquireEditor(resumed.value, record.id);
    QVERIFY(editor);
    QCOMPARE(editor->draftId(), record.id);
    QCOMPARE(editor->viewLeaseCount(), 1);
    QCOMPARE(editor->text(), QStringLiteral("Recovered title\n\nRecovered body"));

    editor->setText(QStringLiteral("Recovered title\n\nRecovered body edited"));
    QVERIFY(editor->save());
    QVERIFY(data->records_.contains(record.id));
    QCOMPARE(data->records_.value(record.id).state, DraftRecord::Editing);

    QVERIFY(editor->close());

    QTRY_COMPARE(raw->saveCalls_, 1);
    QTRY_VERIFY(!data->records_.contains(record.id));
    const auto published = raw->note(record.remoteNoteId);
    QCOMPARE(published.title(), QStringLiteral("Recovered title"));
    QCOMPARE(published.text(), QStringLiteral("Recovered body edited"));
    QCOMPARE(published.backendValue(QStringLiteral("revision")).toString(), QStringLiteral("base-revision"));
}

void DraftManagerTransferTest::missingExistingRemoteIsRoutedAgain()
{
    auto  sourceStorage = std::make_unique<TransferStorage>(QStringLiteral("missing-source"));
    auto *sourceRaw     = registerStorage(std::move(sourceStorage));

    auto       destinationStorage = std::make_unique<TransferStorage>(QStringLiteral("rerouted-destination"));
    auto      *destinationRaw     = registerStorage(std::move(destinationStorage));
    const auto cleanup            = qScopeGuard([sourceRaw, destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
        if (manager->storage(sourceRaw->systemName()) == sourceRaw)
            manager->unregisterStorage(sourceRaw);
    });

    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id           = QUuid::createUuid();
    record.operation    = DraftRecord::Publish;
    record.state        = DraftRecord::Ready;
    record.storageId    = sourceRaw->systemName();
    record.remoteNoteId = QStringLiteral("missing-note");
    record.title        = QStringLiteral("Recovered");
    record.body         = QStringLiteral("Durable body");
    record.format       = Note::Markdown;
    record.backendData.insert(QStringLiteral("etag"), QStringLiteral("dead-etag"));
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    drafts.setPrePublicationHandler([&drafts, destinationRaw](DraftRecord *candidate) {
        if (candidate && candidate->state == DraftRecord::NeedsRouting)
            return drafts.retargetDraftForPublication(candidate, destinationRaw->systemName());
        return DraftStoreError {};
    });

    drafts.publishPending();

    QTRY_COMPARE(destinationRaw->saveCalls_, 1);
    QTRY_VERIFY(!data->records_.contains(record.id));
    QCOMPARE(destinationRaw->notes_.size(), 1);
    const auto published = destinationRaw->notes_.constFirst();
    QCOMPARE(published.title(), record.title);
    QCOMPARE(published.text(), record.body);
    QVERIFY(!published.backendData().contains(QStringLiteral("etag")));
}

void DraftManagerTransferTest::terminalMissingRemoteRetryRecoversAfterReopen()
{
    auto  sourceStorage = std::make_unique<TransferStorage>(QStringLiteral("stuck-source"));
    auto *sourceRaw     = registerStorage(std::move(sourceStorage));

    auto       destinationStorage = std::make_unique<TransferStorage>(QStringLiteral("stuck-reroute"));
    auto      *destinationRaw     = registerStorage(std::move(destinationStorage));
    const auto cleanup            = qScopeGuard([sourceRaw, destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
        if (manager->storage(sourceRaw->systemName()) == sourceRaw)
            manager->unregisterStorage(sourceRaw);
    });

    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id           = QUuid::createUuid();
    record.operation    = DraftRecord::Publish;
    record.state        = DraftRecord::Retry;
    record.storageId    = sourceRaw->systemName();
    record.remoteNoteId = QStringLiteral("missing-note");
    record.title        = QStringLiteral("Recovered");
    record.body         = QStringLiteral("Edited recovery body");
    record.format       = Note::Markdown;
    record.lastError    = QStringLiteral("Note was not found");
    record.retryAt      = {};
    record.revision     = 53;
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    drafts.setPrePublicationHandler([&drafts, destinationRaw](DraftRecord *candidate) {
        if (candidate && candidate->state == DraftRecord::NeedsRouting)
            return drafts.retargetDraftForPublication(candidate, destinationRaw->systemName());
        return DraftStoreError {};
    });

    const auto resumed = drafts.resumeNoteForEditingDraft(record.id);
    QVERIFY2(resumed, qPrintable(resumed.error.message));
    auto *editor = drafts.acquireEditor(resumed.value, record.id);
    QVERIFY(editor);
    QCOMPARE(editor->text(), QStringLiteral("Recovered\n\nEdited recovery body"));
    QVERIFY(editor->close());

    QTRY_COMPARE(destinationRaw->saveCalls_, 1);
    QTRY_VERIFY(!data->records_.contains(record.id));
    QCOMPARE(destinationRaw->notes_.constFirst().text(), record.body);
}

void DraftManagerTransferTest::tracksAllSourceLeasesAcrossDistinctDraftIds()
{
    TransferStorage storage(QStringLiteral("lease-source"));
    const auto   note = storage.addStored(QStringLiteral("note"), QStringLiteral("Lease note"), QStringLiteral("Body"));
    DraftManager drafts(std::make_unique<MemoryDraftStore>());

    const auto first  = drafts.acquireEditingSession(note);
    const auto second = drafts.acquireEditingSession(note, QUuid::createUuid());
    QVERIFY(first != second);
    QCOMPARE(drafts.editingSessionCountForNote(storage.systemName(), note.id()), 2);

    QVERIFY(drafts.releaseEditingSession(second));
    QCOMPARE(drafts.editingSessionCountForNote(storage.systemName(), note.id()), 1);

    const auto joined = drafts.acquireEditingSession(note);
    QCOMPARE(joined, first);
    QCOMPARE(drafts.editingSessionCount(first), 2);
    QVERIFY(!drafts.releaseEditingSession(first));
    QVERIFY(drafts.releaseEditingSession(first));
    QCOMPARE(drafts.editingSessionCountForNote(storage.systemName(), note.id()), 0);
}

void DraftManagerTransferTest::queuesDeletionForEveryPostAckTransferIdentity()
{
    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord transfer;
    transfer.id                    = QUuid::createUuid();
    transfer.operation             = DraftRecord::Publish;
    transfer.state                 = DraftRecord::Retry;
    transfer.storageId             = QStringLiteral("destination");
    transfer.remoteNoteId          = QStringLiteral("destination-note");
    transfer.removeSourceStorageId = QStringLiteral("source");
    transfer.removeSourceNoteId    = QStringLiteral("source-note");
    transfer.lastError             = QStringLiteral("source cleanup was not queued");
    data->records_.insert(transfer.id, transfer);

    DraftManager drafts(std::move(store));
    const auto   error = drafts.queueDraftDeletion(transfer.id);
    QVERIFY2(!error, qPrintable(error.message));
    QVERIFY(!data->records_.contains(transfer.id));

    QList<QPair<QString, QString>> removals;
    for (const auto &record : std::as_const(data->records_)) {
        QCOMPARE(record.operation, DraftRecord::Delete);
        removals.append({ record.storageId, record.remoteNoteId });
    }
    QCOMPARE(removals.size(), 2);
    QVERIFY(removals.contains({ QStringLiteral("destination"), QStringLiteral("destination-note") }));
    QVERIFY(removals.contains({ QStringLiteral("source"), QStringLiteral("source-note") }));
}

void DraftManagerTransferTest::failedLiveRetargetLeavesDraftAndIdentityUnchanged()
{
    auto sourceStorage = std::make_unique<TransferStorage>(QStringLiteral("retarget-atomic-source"));
    auto source
        = sourceStorage->addStored(QStringLiteral("source-note"), QStringLiteral("Source"), QStringLiteral("Body"));
    source.setBackendValue(QStringLiteral("etag"), QStringLiteral("source-etag"));
    auto *sourceRaw = registerStorage(std::move(sourceStorage));

    auto destinationStorage          = std::make_unique<TransferStorage>(QStringLiteral("retarget-atomic-destination"));
    destinationStorage->failCreates_ = true;
    auto      *destinationRaw        = registerStorage(std::move(destinationStorage));
    const auto cleanup               = qScopeGuard([sourceRaw, destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
        if (manager->storage(sourceRaw->systemName()) == sourceRaw)
            manager->unregisterStorage(sourceRaw);
    });

    auto         store = std::make_unique<MemoryDraftStore>();
    auto        *data  = store.get();
    DraftManager drafts(std::move(store));
    NoteEditor   editor(source, drafts);
    editor.setText(QStringLiteral("Source\n\nEdited body"));
    QVERIFY(editor.save());

    const auto before = data->records_.value(editor.draftId());
    QVERIFY(!editor.retargetStorage(destinationRaw->systemName()));
    QCOMPARE(editor.storageId(), sourceRaw->systemName());
    QCOMPARE(editor.noteId(), source.id());

    const auto after = data->records_.value(editor.draftId());
    QCOMPARE(after.storageId, before.storageId);
    QCOMPARE(after.remoteNoteId, before.remoteNoteId);
    QCOMPARE(after.removeSourceStorageId, before.removeSourceStorageId);
    QCOMPARE(after.removeSourceNoteId, before.removeSourceNoteId);
    QCOMPARE(after.backendData, before.backendData);
}

void DraftManagerTransferTest::reusesDetachedRecoveryModelWhenStorageReturns()
{
    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id           = QUuid::createUuid();
    record.operation    = DraftRecord::Publish;
    record.state        = DraftRecord::Editing;
    record.storageId    = QStringLiteral("late-storage");
    record.remoteNoteId = QStringLiteral("remote-note");
    record.title        = QStringLiteral("Recovered title");
    record.body         = QStringLiteral("Local durable body");
    record.format       = Note::Markdown;
    record.backendData.insert(QStringLiteral("etag"), QStringLiteral("base-etag"));
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    Note         detached(new NoteData(nullptr));
    detached.setId(record.remoteNoteId);
    auto *first = drafts.acquireEditor(detached, record.id);
    QVERIFY(first);
    QCOMPARE(first->storageId(), QString());
    QCOMPARE(first->text(), QStringLiteral("Recovered title\n\nLocal durable body"));

    auto       storage = std::make_unique<TransferStorage>(record.storageId);
    const auto remote  = storage->addStored(record.remoteNoteId, QStringLiteral("Stale remote title"),
                                            QStringLiteral("Stale remote body"));
    auto      *raw     = registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([raw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });

    auto *second = drafts.acquireEditor(remote);
    QCOMPARE(second, first);
    QCOMPARE(first->viewLeaseCount(), 2);
    QCOMPARE(first->storageId(), raw->systemName());
    QCOMPARE(first->noteId(), record.remoteNoteId);
    QCOMPARE(first->text(), QStringLiteral("Recovered title\n\nLocal durable body"));
    QCOMPARE(first->note().backendValue(QStringLiteral("etag")).toString(), QStringLiteral("base-etag"));

    QVERIFY(first->discardAndClose());
}

void DraftManagerTransferTest::closesDetachedRecoveryModelByDurableAlias()
{
    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord record;
    record.id           = QUuid::createUuid();
    record.operation    = DraftRecord::Publish;
    record.state        = DraftRecord::Editing;
    record.storageId    = QStringLiteral("offline-source");
    record.remoteNoteId = QStringLiteral("remote-note");
    record.title        = QStringLiteral("Recovered");
    record.body         = QStringLiteral("Body");
    record.format       = Note::Markdown;
    data->records_.insert(record.id, record);

    DraftManager drafts(std::move(store));
    Note         detached(new NoteData(nullptr));
    detached.setId(record.remoteNoteId);
    auto *editor = drafts.acquireEditor(detached, record.id);
    QVERIFY(editor);
    QCOMPARE(editor->storageId(), QString());
    QCOMPARE(drafts.editingSessionCountForNote(record.storageId, record.remoteNoteId), 1);

    QSignalSpy closeRequested(editor, &NoteEditor::externalCloseRequested);
    const auto error = drafts.discardEditingSessionsForNote(record.storageId, record.remoteNoteId);
    QVERIFY2(!error, qPrintable(error.message));
    QCOMPARE(closeRequested.count(), 1);
    QCOMPARE(editor->viewLeaseCount(), 0);
    QCOMPARE(drafts.editingSessionCount(record.id), 0);
    QVERIFY(data->records_.contains(record.id)); // Closing views never owns DraftStore mutation.
    QCOMPARE(data->records_.value(record.id).state, DraftRecord::Editing);
}

void DraftManagerTransferTest::recyclePreparationPreservesPostAckSourceCleanup()
{
    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord transfer;
    transfer.id                    = QUuid::createUuid();
    transfer.operation             = DraftRecord::Publish;
    transfer.state                 = DraftRecord::Retry;
    transfer.storageId             = QStringLiteral("destination");
    transfer.remoteNoteId          = QStringLiteral("destination-note");
    transfer.removeSourceStorageId = QStringLiteral("source");
    transfer.removeSourceNoteId    = QStringLiteral("source-note");
    transfer.title                 = QStringLiteral("Moved note");
    transfer.body                  = QStringLiteral("Body");
    transfer.format                = Note::Markdown;
    data->records_.insert(transfer.id, transfer);

    DraftManager drafts(std::move(store));
    Note         detached(new NoteData(nullptr));
    detached.setId(transfer.remoteNoteId);
    auto *editor = drafts.acquireEditor(detached, transfer.id);
    QVERIFY(editor);
    editor->setText(QStringLiteral("Moved note\n\nLatest local body"));

    const auto recycleFolder = QUuid::createUuid();
    const auto prepared      = drafts.prepareForRecycle({}, {}, recycleFolder, transfer.id);
    QVERIFY2(prepared, qPrintable(prepared.error.message));
    QCOMPARE(prepared.value.storageId, transfer.storageId);
    QCOMPARE(prepared.value.noteId, transfer.remoteNoteId);
    QCOMPARE(editor->viewLeaseCount(), 0);

    QVERIFY(data->records_.contains(transfer.id));
    const auto recycledDraft = data->records_.value(transfer.id);
    QCOMPARE(recycledDraft.operation, DraftRecord::Publish);
    QCOMPARE(recycledDraft.state, DraftRecord::Editing);
    QCOMPARE(prepared.value.draftId, transfer.id);
    QCOMPARE(recycledDraft.folderId, recycleFolder);
    QVERIFY(recycledDraft.folderUserOverride);
    QCOMPARE(recycledDraft.title, QStringLiteral("Moved note"));
    QCOMPARE(recycledDraft.body, QStringLiteral("Latest local body"));
    QCOMPARE(recycledDraft.removeSourceStorageId, transfer.removeSourceStorageId);
    QCOMPARE(recycledDraft.removeSourceNoteId, transfer.removeSourceNoteId);

    int deleteRecords = 0;
    for (const auto &record : std::as_const(data->records_)) {
        if (record.operation == DraftRecord::Delete)
            ++deleteRecords;
    }
    QCOMPARE(deleteRecords, 0); // Source cleanup waits for successful recycle publication.
}

void DraftManagerTransferTest::lifecycleViewClosureDoesNotDiscardTransferRecord()
{
    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord transfer;
    transfer.id        = QUuid::createUuid();
    transfer.operation = DraftRecord::Publish;
    transfer.state     = DraftRecord::Editing;
    transfer.storageId = QStringLiteral("destination");
    transfer.remoteNoteId.clear();
    transfer.removeSourceStorageId = QStringLiteral("source");
    transfer.removeSourceNoteId    = QStringLiteral("source-note");
    transfer.title                 = QStringLiteral("Moved note");
    transfer.body                  = QStringLiteral("Body");
    transfer.format                = Note::Markdown;
    data->records_.insert(transfer.id, transfer);

    DraftManager drafts(std::move(store));
    Note         detached(new NoteData(nullptr));
    auto        *editor = drafts.acquireEditor(detached, transfer.id);
    QVERIFY(editor);

    const auto closeError
        = drafts.discardEditingSessionsForNote(transfer.removeSourceStorageId, transfer.removeSourceNoteId);
    QVERIFY2(!closeError, qPrintable(closeError.message));
    QCOMPARE(editor->viewLeaseCount(), 0);
    QVERIFY(data->records_.contains(transfer.id));
    QCOMPARE(data->records_.value(transfer.id).removeSourceStorageId, transfer.removeSourceStorageId);
    QCOMPARE(data->records_.value(transfer.id).removeSourceNoteId, transfer.removeSourceNoteId);
}

void DraftManagerTransferTest::recycleCancelsPreAckTransferBackToSource()
{
    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord transfer;
    transfer.id        = QUuid::createUuid();
    transfer.operation = DraftRecord::Publish;
    transfer.state     = DraftRecord::Editing;
    transfer.storageId = QStringLiteral("destination");
    transfer.remoteNoteId.clear();
    transfer.removeSourceStorageId = QStringLiteral("source");
    transfer.removeSourceNoteId    = QStringLiteral("source-note");
    transfer.title                 = QStringLiteral("Moved note");
    transfer.body                  = QStringLiteral("Body");
    transfer.format                = Note::Markdown;
    transfer.backendData.insert(QStringLiteral("etag"), QStringLiteral("source-etag"));
    data->records_.insert(transfer.id, transfer);

    DraftManager drafts(std::move(store));
    Note         detached(new NoteData(nullptr));
    auto        *editor = drafts.acquireEditor(detached, transfer.id);
    QVERIFY(editor);
    editor->setText(QStringLiteral("Moved note\n\nEdited before trash"));

    const auto recycleFolder = QUuid::createUuid();
    const auto prepared      = drafts.prepareForRecycle({}, {}, recycleFolder, transfer.id);
    QVERIFY2(prepared, qPrintable(prepared.error.message));
    QCOMPARE(prepared.value.storageId, transfer.removeSourceStorageId);
    QCOMPARE(prepared.value.noteId, transfer.removeSourceNoteId);
    QCOMPARE(editor->viewLeaseCount(), 0);

    const auto recycledDraft = data->records_.value(transfer.id);
    QCOMPARE(recycledDraft.storageId, transfer.removeSourceStorageId);
    QCOMPARE(recycledDraft.remoteNoteId, transfer.removeSourceNoteId);
    QVERIFY(recycledDraft.removeSourceStorageId.isEmpty());
    QVERIFY(recycledDraft.removeSourceNoteId.isEmpty());
    QCOMPARE(recycledDraft.backendData, transfer.backendData);
    QCOMPARE(recycledDraft.folderId, recycleFolder);
    QCOMPARE(recycledDraft.state, DraftRecord::Editing);
    QCOMPARE(prepared.value.draftId, transfer.id);
    QCOMPARE(recycledDraft.body, QStringLiteral("Edited before trash"));

    const auto readyError = drafts.retryDraftNow(prepared.value.draftId);
    QVERIFY2(!readyError, qPrintable(readyError.message));
    QCOMPARE(data->records_.value(transfer.id).state, DraftRecord::Ready);
}

void DraftManagerTransferTest::externalRemovalCreatesUnroutedRecoveryCopy()
{
    auto storage = std::make_unique<TransferStorage>(QStringLiteral("external-removal"));
    auto note
        = storage->addStored(QStringLiteral("remote-note"), QStringLiteral("Remote"), QStringLiteral("Original body"));
    note.setBackendValue(QStringLiteral("etag"), QStringLiteral("remote-etag"));
    auto      *raw     = registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([raw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });

    auto         store = std::make_unique<MemoryDraftStore>();
    auto        *data  = store.get();
    DraftManager drafts(std::move(store));
    auto        *editor = drafts.acquireEditor(note);
    QVERIFY(editor);
    editor->setText(QStringLiteral("Recovered\n\nLatest local body"));

    const auto error = drafts.preserveLiveNoteAfterExternalRemoval(raw->systemName(), note.id());
    QVERIFY2(!error, qPrintable(error.message));

    const auto draft = data->records_.value(editor->draftId());
    QCOMPARE(draft.state, DraftRecord::Editing);
    QVERIFY(draft.storageId.isEmpty());
    QVERIFY(draft.remoteNoteId.isEmpty());
    QVERIFY(draft.removeSourceStorageId.isEmpty());
    QVERIFY(draft.removeSourceNoteId.isEmpty());
    QVERIFY(!draft.backendData.contains(QStringLiteral("etag")));
    QCOMPARE(draft.title, QStringLiteral("Recovered"));
    QCOMPARE(draft.body, QStringLiteral("Latest local body"));

    QVERIFY(editor->storageId().isEmpty());
    QVERIFY(editor->noteId().isEmpty());
    QCOMPARE(editor->text(), QStringLiteral("Recovered\n\nLatest local body"));

    QVERIFY(editor->close());
    const auto closed = data->records_.value(editor->draftId());
    QCOMPARE(closed.state, DraftRecord::NeedsRouting);
}

void DraftManagerTransferTest::externalRemovalOfTransferSourceKeepsDestination()
{
    auto        store = std::make_unique<MemoryDraftStore>();
    auto       *data  = store.get();
    DraftRecord transfer;
    transfer.id        = QUuid::createUuid();
    transfer.operation = DraftRecord::Publish;
    transfer.state     = DraftRecord::Editing;
    transfer.storageId = QStringLiteral("destination");
    transfer.remoteNoteId.clear();
    transfer.removeSourceStorageId = QStringLiteral("source");
    transfer.removeSourceNoteId    = QStringLiteral("source-note");
    transfer.title                 = QStringLiteral("Moved");
    transfer.body                  = QStringLiteral("Body");
    transfer.format                = Note::Markdown;
    transfer.backendData.insert(QStringLiteral("etag"), QStringLiteral("source-etag"));
    data->records_.insert(transfer.id, transfer);

    DraftManager drafts(std::move(store));
    Note         detached(new NoteData(nullptr));
    auto        *editor = drafts.acquireEditor(detached, transfer.id);
    QVERIFY(editor);
    editor->setText(QStringLiteral("Moved\n\nDestination edits"));

    const auto error
        = drafts.preserveLiveNoteAfterExternalRemoval(transfer.removeSourceStorageId, transfer.removeSourceNoteId);
    QVERIFY2(!error, qPrintable(error.message));

    const auto updated = data->records_.value(transfer.id);
    QCOMPARE(updated.storageId, transfer.storageId);
    QVERIFY(updated.remoteNoteId.isEmpty());
    QVERIFY(updated.removeSourceStorageId.isEmpty());
    QVERIFY(updated.removeSourceNoteId.isEmpty());
    QCOMPARE(updated.body, QStringLiteral("Destination edits"));
    QCOMPARE(editor->viewLeaseCount(), 1);
}

void DraftManagerTransferTest::lateAckAfterPreAckTrashRemovesOrphanDestination()
{
    auto       sourceStorage = std::make_unique<TransferStorage>(QStringLiteral("late-ack-source"));
    const auto source
        = sourceStorage->addStored(QStringLiteral("source-note"), QStringLiteral("Source"), QStringLiteral("Body"));
    auto *sourceRaw = registerStorage(std::move(sourceStorage));

    auto destinationStorage = std::make_unique<TransferStorage>(QStringLiteral("late-ack-destination"));
    destinationStorage->delaySaveCompletions_ = true;
    auto      *destinationRaw                 = registerStorage(std::move(destinationStorage));
    const auto cleanup                        = qScopeGuard([sourceRaw, destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
        if (manager->storage(sourceRaw->systemName()) == sourceRaw)
            manager->unregisterStorage(sourceRaw);
    });

    auto         store = std::make_unique<MemoryDraftStore>();
    auto        *data  = store.get();
    DraftManager drafts(std::move(store));

    QUuid      draftId;
    const auto stageError = drafts.stageTransfer(source, destinationRaw->systemName(), {}, &draftId);
    QVERIFY2(!stageError, qPrintable(stageError.message));
    QTRY_COMPARE(destinationRaw->saveCalls_, 1);
    QCOMPARE(destinationRaw->notes_.size(), 1); // Remote create happened; ACK is still delayed.
    const auto orphanId = destinationRaw->notes_.constFirst().id();

    const auto recycleFolder = QUuid::createUuid();
    const auto prepared = drafts.prepareForRecycle(destinationRaw->systemName(), draftId.toString(QUuid::WithoutBraces),
                                                   recycleFolder, draftId);
    QVERIFY2(prepared, qPrintable(prepared.error.message));
    QCOMPARE(prepared.value.storageId, sourceRaw->systemName());
    QCOMPARE(prepared.value.noteId, source.id());
    QCOMPARE(prepared.value.draftId, draftId);

    const auto readyError = drafts.retryDraftNow(draftId);
    QVERIFY2(!readyError, qPrintable(readyError.message));

    // Before the late ACK is delivered, the durable intent has already been
    // restored to the source.
    QVERIFY(data->records_.contains(draftId));
    QCOMPARE(data->records_.value(draftId).storageId, sourceRaw->systemName());
    QCOMPARE(data->records_.value(draftId).remoteNoteId, source.id());

    destinationRaw->completeDelayedSaves();

    // The stale ACK must never restore destination routing. Its created object
    // is an orphan relative to current user intent and is durably removed.
    QTRY_VERIFY(destinationRaw->note(orphanId).isNull());

    // Source recycle publication may have completed by now, in which case the
    // publish draft is correctly gone. If it is still pending, it must still
    // point at the source; either way the source object remains authoritative.
    if (data->records_.contains(draftId)) {
        QCOMPARE(data->records_.value(draftId).storageId, sourceRaw->systemName());
        QCOMPARE(data->records_.value(draftId).remoteNoteId, source.id());
    }
    QVERIFY(!sourceRaw->note(source.id()).isNull());
}

void DraftManagerTransferTest::lateAckOnSameTargetAdoptsRemoteIdentity()
{
    auto destinationStorage = std::make_unique<TransferStorage>(QStringLiteral("late-ack-same-target"));
    destinationStorage->delaySaveCompletions_ = true;
    auto      *destinationRaw                 = registerStorage(std::move(destinationStorage));
    const auto cleanup                        = qScopeGuard([destinationRaw]() {
        auto *manager = NoteManager::instance();
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
    });

    auto         store = std::make_unique<MemoryDraftStore>();
    auto        *data  = store.get();
    DraftManager drafts(std::move(store));

    Note local = destinationRaw->createNote();
    local.setTitle(QStringLiteral("New note"));
    local.setText(QStringLiteral("First body"), Note::Markdown);
    const auto draftId = drafts.acquireEditingSession(local);
    QVERIFY(!draftId.isNull());
    QVERIFY(!drafts.saveEditing(draftId, local, local.title(), local.text(), local.format()));
    QVERIFY(!drafts.markReady(draftId));
    QVERIFY(drafts.releaseEditingSession(draftId));

    QTRY_COMPARE(destinationRaw->saveCalls_, 1);
    QCOMPARE(destinationRaw->notes_.size(), 1);
    const auto acknowledgedId = destinationRaw->notes_.constFirst().id();

    // Reopen while the remote create has happened but its ACK is still in
    // flight. This logically retires the publication without cancelling the
    // side-effecting job.
    const auto resumed = drafts.resumeNoteForEditingDraft(draftId);
    QVERIFY2(resumed, qPrintable(resumed.error.message));
    auto *editor = drafts.acquireEditor(resumed.value, draftId);
    QVERIFY(editor);
    editor->setText(QStringLiteral("New note\n\nSecond body"));
    QVERIFY(editor->save());

    destinationRaw->completeDelayedSaves();

    QTRY_VERIFY(data->records_.contains(draftId));
    const auto adopted = data->records_.value(draftId);
    QCOMPARE(adopted.storageId, destinationRaw->systemName());
    QCOMPARE(adopted.remoteNoteId, acknowledgedId);
    QCOMPARE(adopted.state, DraftRecord::Editing);
    QCOMPARE(adopted.body, QStringLiteral("Second body"));
    QCOMPARE(destinationRaw->notes_.size(), 1);

    QVERIFY(editor->discardAndClose());
}

void DraftManagerTransferTest::auditRecycleWithoutKnownDraft()
{
    auto        *raw     = registerStorage(std::make_unique<TransferStorage>(QStringLiteral("audit-recycle")));
    const auto   cleanup = qScopeGuard([raw] { NoteManager::instance()->unregisterStorage(raw); });
    const auto   note    = raw->addStored(QStringLiteral("id"), QStringLiteral("Title"), QStringLiteral("Old"));
    auto         store   = std::make_unique<MemoryDraftStore>();
    auto        *data    = store.get();
    DraftManager drafts(std::move(store));
    auto        *editor = drafts.acquireEditor(note);
    const auto   id     = editor->draftId();
    editor->setText(QStringLiteral("Title\n\nUnsaved new body"));
    const auto prepared = drafts.prepareForRecycle(raw->systemName(), note.id(), QUuid::createUuid());
    QVERIFY(prepared);
    QCOMPARE(editor->viewLeaseCount(), 0);
    QVERIFY2(data->records_.contains(id), "Recycle closed the live model without checkpointing its contents");
    QCOMPARE(data->records_.value(id).body, QStringLiteral("Unsaved new body"));
}

void DraftManagerTransferTest::auditDeleteFailureLeavesPublishableRecord()
{
    auto        *raw     = registerStorage(std::make_unique<TransferStorage>(QStringLiteral("audit-delete")));
    const auto   cleanup = qScopeGuard([raw] { NoteManager::instance()->unregisterStorage(raw); });
    const auto   note    = raw->addStored(QStringLiteral("id"), QStringLiteral("Title"), QStringLiteral("Old"));
    auto         store   = std::make_unique<MemoryDraftStore>();
    auto        *data    = store.get();
    DraftManager drafts(std::move(store));
    const auto   id = drafts.acquireEditingSession(note);
    QVERIFY(!drafts.saveEditing(id, note, note.title(), QStringLiteral("New"), note.format()));
    QVERIFY(!drafts.markReady(id));
    drafts.releaseEditingSession(id);
    data->failRemoveId_ = id;
    QVERIFY(drafts.queueDraftDeletion(id));
    bool deletionQueued = false;
    for (const auto &record : data->records_)
        deletionQueued |= record.operation == DraftRecord::Delete;
    QVERIFY(deletionQueued);
    const auto remaining = data->records_.value(id);
    QVERIFY2(remaining.state != DraftRecord::Ready && remaining.state != DraftRecord::Publishing
                 && remaining.state != DraftRecord::Retry,
             "The failed Delete conversion left both Delete and Publish runnable for the same note");
    QCOMPARE(remaining.state, DraftRecord::Deleting);

    // The durable non-publishable root is also the restart/retry cursor: once
    // the injected store failure disappears, conversion is idempotently
    // completed without making the old Publish executable again.
    data->failRemoveId_ = {};
    QVERIFY(!drafts.queueDraftDeletion(id));
    QVERIFY(!data->records_.contains(id));
}

void DraftManagerTransferTest::backgroundSuspensionDrainsPublicationAndDefersNewWork()
{
    auto storage = std::make_unique<TransferStorage>(QStringLiteral("background-publication"));
    storage->delaySaveCompletions_ = true;
    auto *raw = registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([raw] { NoteManager::instance()->unregisterStorage(raw); });
    auto store = std::make_unique<MemoryDraftStore>();
    auto *data = store.get();
    DraftManager drafts(std::move(store));

    const auto enqueue = [&] {
        DraftRecord record;
        record.id = QUuid::createUuid();
        record.operation = DraftRecord::Publish;
        record.state = DraftRecord::Ready;
        record.storageId = raw->systemName();
        record.title = QStringLiteral("Title");
        record.body = QStringLiteral("Body");
        record.format = Note::Markdown;
        record.revision = 1;
        record.updatedAt = QDateTime::currentDateTimeUtc();
        data->records_.insert(record.id, record);
        return record.id;
    };
    const auto first = enqueue();
    QVERIFY(!drafts.suspendPublicationWhenIdle());
    QTRY_COMPARE(raw->saveCalls_, 1);
    QVERIFY(!drafts.suspendPublicationWhenIdle());
    raw->completeDelayedSaves();
    QTRY_VERIFY(!data->records_.contains(first));
    QVERIFY(drafts.suspendPublicationWhenIdle());

    const auto second = enqueue();
    drafts.publishPending();
    QCOMPARE(raw->saveCalls_, 1);
    QCOMPARE(data->records_.value(second).state, DraftRecord::Ready);
    drafts.resumePublication();
    QTRY_COMPARE(raw->saveCalls_, 2);
    raw->completeDelayedSaves();
    QTRY_VERIFY(!data->records_.contains(second));
}

void DraftManagerTransferTest::auditLateAckPreservesFavorite()
{
    auto storage                   = std::make_unique<TransferStorage>(QStringLiteral("audit-late-favorite"));
    storage->delaySaveCompletions_ = true;
    storage->supportsFavorite_     = true;
    auto        *raw               = registerStorage(std::move(storage));
    const auto   cleanup           = qScopeGuard([raw] { NoteManager::instance()->unregisterStorage(raw); });
    auto         store             = std::make_unique<MemoryDraftStore>();
    auto        *data              = store.get();
    DraftManager drafts(std::move(store));
    auto         note = raw->createNote();
    note.setTitle(QStringLiteral("Title"));
    note.setText(QStringLiteral("Body"), Note::Markdown);
    note.setFavorite(false);
    const auto id = drafts.acquireEditingSession(note);
    QVERIFY(!drafts.saveEditing(id, note, note.title(), note.text(), note.format()));
    QVERIFY(!drafts.markReady(id));
    drafts.releaseEditingSession(id);
    QTRY_COMPARE(raw->saveCalls_, 1);
    const auto resumed = drafts.resumeNoteForEditingDraft(id);
    QVERIFY(resumed);
    auto *editor = drafts.acquireEditor(resumed.value, id);
    editor->setFavorite(true);
    QVERIFY(editor->save());
    raw->completeDelayedSaves();
    QVERIFY(data->records_.value(id).backendData.value(QString::fromLatin1(FavoriteBackendKey)).toBool());
}

void DraftManagerTransferTest::lateCreateAckDuringDeleteQueuesOrphan()
{
    auto storage                   = std::make_unique<TransferStorage>(QStringLiteral("delete-late-create"));
    storage->delaySaveCompletions_ = true;
    auto      *raw                 = registerStorage(std::move(storage));
    const auto cleanup             = qScopeGuard([raw] { NoteManager::instance()->unregisterStorage(raw); });

    auto         store = std::make_unique<MemoryDraftStore>();
    auto        *data  = store.get();
    DraftManager drafts(std::move(store));

    auto note = raw->createNote();
    note.setTitle(QStringLiteral("Delete me"));
    note.setText(QStringLiteral("Body"), Note::Markdown);
    const auto id = drafts.acquireEditingSession(note);
    QVERIFY(!drafts.saveEditing(id, note, note.title(), note.text(), note.format()));
    QVERIFY(!drafts.markReady(id));
    drafts.releaseEditingSession(id);

    QTRY_COMPARE(raw->saveCalls_, 1);
    QCOMPARE(raw->notes_.size(), 1);
    const auto orphanId = raw->notes_.constFirst().id();

    // No remote id is known locally yet, so permanent delete can only retire
    // the Publish root. The delayed create ACK supplies the object that must be
    // cleaned up as an orphan.
    QVERIFY(!drafts.queueDraftDeletion(id));
    QVERIFY(!data->records_.contains(id));

    raw->completeDelayedSaves();
    QTRY_VERIFY(raw->note(orphanId).isNull());
}

void DraftManagerTransferTest::auditDeletingSurvivesStorageDisable()
{
    auto        *raw     = registerStorage(std::make_unique<TransferStorage>(QStringLiteral("audit-disable-deleting")));
    const auto   cleanup = qScopeGuard([raw] { NoteManager::instance()->unregisterStorage(raw); });
    const auto   note    = raw->addStored(QStringLiteral("id"), QStringLiteral("Title"), QStringLiteral("Body"));
    auto         store   = std::make_unique<MemoryDraftStore>();
    auto        *data    = store.get();
    DraftManager drafts(std::move(store));
    const auto   id = drafts.acquireEditingSession(note);
    QVERIFY(!drafts.saveEditing(id, note, note.title(), note.text(), note.format()));
    QVERIFY(!drafts.markReady(id));
    drafts.releaseEditingSession(id);
    data->failRemoveId_ = id;
    QVERIFY(drafts.queueDraftDeletion(id));
    QCOMPARE(data->records_.value(id).state, DraftRecord::Deleting);

    (drafts.*auditHandler(AuditStorageRemoval {}))(raw);
    const auto remaining = data->records_.value(id);
    QCOMPARE(remaining.state, DraftRecord::Deleting);
    QCOMPARE(remaining.storageId, raw->systemName());
    QCOMPARE(remaining.remoteNoteId, note.id());
}

QTEST_MAIN(DraftManagerTransferTest)
#include "draftmanagertransfer_test.moc"
