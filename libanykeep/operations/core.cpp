#include "operations/controller.h"

#include "draftmanager.h"
#include "foldercatalogmanager.h"
#include "folderoperationscontroller.h"
#include "noteeditor.h"
#include "notemanager.h"
#include "notestorage.h"
#include "storagejob.h"

#include <QCoreApplication>
#include <QLoggingCategory>

namespace AnyKeep {

Q_LOGGING_CATEGORY(logNoteOperations, "anykeep.persistence.noteoperations")

NoteOperationsController::NoteOperationsController(DraftManager *drafts, FolderCatalogManager *catalog,
                                                   QObject *parent) :
    QObject(parent), draftManager_(drafts), folderCatalogManager_(catalog), folderOperations_(catalog->operations())
{
    folderOperations_->observeDraftManager(drafts);
    connect(folderOperations_, &FolderOperationsController::busyChanged, this, &NoteOperationsController::busyChanged);
    connect(folderOperations_, &FolderOperationsController::errorStringChanged, this, [this] {
        if (!folderOperations_->errorString().isEmpty())
            setError(folderOperations_->errorString());
    });
    connect(folderOperations_, &FolderOperationsController::assignmentFinished, this,
            [this](const QString &storageId, const QString &noteId, const QUuid &folderId, bool nativeStored) {
                if (!nativeStored)
                    return;
                auto *editor = draftManager_->liveEditorForNote(storageId, noteId);
                if (editor && editor->folderId() == folderId)
                    editor->markFolderPersisted(folderId);
            });

    connect(drafts, &DraftManager::draftPublished, this, [this](const QUuid &id, const Note &note) {
        const auto move = pendingMoves_.value(id);
        const auto batch = pendingReorders_.constFind(move.reorderBatchId);
        // Retargeting/rules can change a draft's destination while it is open.
        // Never insert its resulting ID into a different storage's order.
        const bool matches = batch != pendingReorders_.cend() && batch->storage
            && batch->storage->systemName() == note.storageId();
        finishPendingMove(id, matches ? note.id() : QString());
    });
    connect(drafts, &DraftManager::draftPublishFailed, this, [this](const QUuid &id, const QString &message) {
        auto move = pendingMoves_.find(id);
        if (move == pendingMoves_.end())
            return;
        const auto draft = draftManager_->pendingDraft(id);
        // A retryable failure is still a durable move. Keep its drop boundary
        // in this process, but don't count the idle retry as active work.
        if (!move->reorderBatchId.isNull() && draft && draft.value.retryAt.isValid()) {
            if (move->operationStarted) {
                move->operationStarted = false;
                endOperation();
            }
        } else {
            finishPendingMove(id, {});
        }
        setError(message);
    });
    // draftPublished follows draftsChanged in the same transaction. Pruning
    // at the next event turn must not mistake that successful ACK for discard.
    connect(drafts, &DraftManager::draftsChanged, this, &NoteOperationsController::prunePendingMoves,
            Qt::QueuedConnection);
}

bool NoteOperationsController::busy() const
{
    return pendingOperations_ > 0 || folderOperations_->busy();
}

void NoteOperationsController::beginOperation()
{
    const bool oldBusy = busy();
    ++pendingOperations_;
    if (oldBusy != busy())
        emit busyChanged();
}

void NoteOperationsController::endOperation()
{
    const bool oldBusy = busy();
    pendingOperations_ = qMax(0, pendingOperations_ - 1);
    if (oldBusy != busy())
        emit busyChanged();
}

void NoteOperationsController::setError(const QString &error)
{
    if (!error.isEmpty())
        qCWarning(logNoteOperations) << "Note operation failed:" << error;
    // A later workspace may have cleared its UI error independently.
    // Forward each operation result even if its error text did not change.
    errorString_ = error;
    emit errorStringChanged();
}

void NoteOperationsController::trackPendingMove(const QUuid &draftId, PendingMove move)
{
    // A second explicit move supersedes a previous drop boundary.
    finishPendingMove(draftId, {});
    if (move.reorderBatchId.isNull() && !move.operationStarted)
        return;
    pendingMoves_.insert(draftId, move);
    if (move.operationStarted)
        beginOperation();
}

void NoteOperationsController::finishPendingMove(const QUuid &draftId, const QString &destinationNoteId)
{
    if (!pendingMoves_.contains(draftId))
        return;
    const auto move = pendingMoves_.take(draftId);
    completePendingReorderMove(move.reorderBatchId, move.reorderIndex, destinationNoteId);
    if (move.operationStarted)
        endOperation();
}

void NoteOperationsController::prunePendingMoves()
{
    for (const auto &id : pendingMoves_.keys()) {
        const auto draft = draftManager_->pendingDraft(id);
        const auto move = pendingMoves_.value(id);
        const auto batch = pendingReorders_.constFind(move.reorderBatchId);
        const bool abandonedOrder = batch != pendingReorders_.cend()
            && (!batch->storage || (draft && (draft.value.storageId != batch->storage->systemName()
                                             || FolderCatalog::isRecycleBinId(draft.value.folderId))));
        if (abandonedOrder || (draft && draft.value.operation != DraftRecord::Publish)
            || (!draft && draft.error.code == DraftStoreError::NotFound && !draftManager_->liveEditorForDraft(id))) {
            finishPendingMove(id, {});
        }
    }
}

bool NoteOperationsController::isRecycledNote(const QString &storageId, const QString &noteId) const
{
    if (storageId.isEmpty() || noteId.isEmpty())
        return false;
    if (storageId == DraftManager::draftsStorageId()) {
        const auto draft = draftManager_->pendingDraft(QUuid(noteId));
        return draft && FolderCatalog::isRecycleBinId(draft.value.folderId);
    }
    const auto pending = draftManager_->pendingDraftForNote(storageId, noteId);
    if (pending)
        return FolderCatalog::isRecycleBinId(pending.value.folderId);
    const QUuid presentedDraftId(noteId);
    const auto  presentedDraft = draftManager_->pendingDraft(presentedDraftId);
    if (presentedDraft && presentedDraft.value.storageId == storageId)
        return FolderCatalog::isRecycleBinId(presentedDraft.value.folderId);
    return folderCatalogManager_ && folderCatalogManager_->isAvailable()
        && folderCatalogManager_->catalog().isRecycled(storageId, noteId);
}

QUuid NoteOperationsController::effectiveFolderId(const Note &note) const
{
    if (note.isNull() || !folderCatalogManager_ || !folderCatalogManager_->isAvailable())
        return note.folderId();

    const auto &catalog = folderCatalogManager_->catalog();
    if (const auto *assignment = catalog.assignment(note.storageId(), note.id())) {
        return !assignment->tombstone && catalog.folder(assignment->folderId) ? assignment->folderId : QUuid {};
    }
    return catalog.folder(note.folderId()) ? note.folderId() : QUuid {};
}

} // namespace AnyKeep
