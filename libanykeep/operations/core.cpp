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

NoteOperationsController::NoteOperationsController(DraftManager *drafts, FolderCatalogManager *catalog) :
    QObject(drafts), draftManager_(drafts), folderCatalogManager_(catalog), folderOperations_(catalog->operations())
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
        const auto it = pendingMoves_.constFind(id);
        if (it == pendingMoves_.cend())
            return;
        const auto &storage = it->reorder->storage;
        finishPendingMove(id, storage && storage->systemName() == note.storageId() ? note.id() : QString());
    });
    connect(drafts, &DraftManager::draftPublishFailed, this, [this](const QUuid &id, const QString &message) {
        if (!pendingMoves_.contains(id))
            return;
        const auto draft = draftManager_->pendingDraft(id);
        if (draft && !draft.value.retryAt.isValid())
            finishPendingMove(id, {});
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
    Q_ASSERT(pendingOperations_ > 0);
    --pendingOperations_;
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

void NoteOperationsController::trackPendingMove(const QUuid &draftId, const Reorder &reorder, int index)
{
    finishPendingMove(draftId, {});
    if (reorder)
        pendingMoves_.insert(draftId, { reorder, index });
}

void NoteOperationsController::finishPendingMove(const QUuid &draftId, const QString &destinationNoteId)
{
    if (auto move = pendingMoves_.take(draftId); move.reorder)
        completePendingReorderMove(move.reorder, move.index, destinationNoteId);
}

void NoteOperationsController::prunePendingMoves()
{
    for (const auto &id : pendingMoves_.keys()) {
        const auto draft = draftManager_->pendingDraft(id);
        const auto storage = pendingMoves_.value(id).reorder->storage;
        // Retargeting, recycling and discarding all invalidate the original drop.
        if (!storage || (draft && (draft.value.storageId != storage->systemName()
                                  || FolderCatalog::isRecycleBinId(draft.value.folderId)))
            || (!draft && draft.error.code == DraftStoreError::NotFound)) {
            finishPendingMove(id, {});
        }
    }
}

QUuid NoteOperationsController::sourceDraftId(const QString &storageId, const QString &noteId) const
{
    if (storageId == DraftManager::draftsStorageId())
        return QUuid(noteId);
    if (auto *editor = draftManager_->liveEditorForNote(storageId, noteId))
        return editor->draftId();
    if (const auto draft = draftManager_->pendingDraftForNote(storageId, noteId))
        return draft.value.id;
    // A pending destination without a remote ID is presented under its draft UUID.
    const QUuid id(noteId);
    if (id.isNull())
        return {};
    const auto presented = draftManager_->pendingDraft(id);
    return presented && presented.value.storageId == storageId ? id : QUuid {};
}

bool NoteOperationsController::isRecycledNote(const QString &storageId, const QString &noteId) const
{
    if (const auto draft = draftManager_->pendingDraft(sourceDraftId(storageId, noteId)))
        return FolderCatalog::isRecycleBinId(draft.value.folderId);
    return folderCatalogManager_->isAvailable() && folderCatalogManager_->catalog().isRecycled(storageId, noteId);
}

QUuid NoteOperationsController::effectiveFolderId(const Note &note) const
{
    if (note.isNull() || !folderCatalogManager_->isAvailable())
        return note.folderId();

    const auto &catalog = folderCatalogManager_->catalog();
    if (const auto *assignment = catalog.assignment(note.storageId(), note.id())) {
        return !assignment->tombstone && catalog.folder(assignment->folderId) ? assignment->folderId : QUuid {};
    }
    return catalog.folder(note.folderId()) ? note.folderId() : QUuid {};
}

} // namespace AnyKeep
