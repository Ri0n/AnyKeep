#include "operations/controller.h"

#include "draftmanager.h"
#include "folderoperationscontroller.h"
#include "noteeditor.h"
#include "notemanager.h"
#include "notesindex.h"
#include "notestorage.h"
#include "storagejob.h"

#include <QSet>
#include <algorithm>
#include <memory>
#include <utility>

namespace AnyKeep {

bool NoteOperationsController::moveNote(const QString &sourceStorageId, const QString &noteId,
                                        const QString &destinationStorageId)
{
    return moveNoteAt(sourceStorageId, noteId, destinationStorageId);
}

bool NoteOperationsController::moveNoteAt(const QString &sourceStorageId, const QString &noteId,
                                          const QString &destinationStorageId, const Reorder &reorder,
                                          int index, std::function<void(bool, const QString &)> prepared)
{
    const auto report = [this, reorder, index, prepared = std::move(prepared)](bool success) {
        const auto error = success ? QString() : errorString_;
        if (!success)
            completePendingReorderMove(reorder, index, {});
        if (prepared)
            prepared(success, error);
        return success;
    };
    setError({});
    if (sourceStorageId.isEmpty() || noteId.isEmpty() || destinationStorageId.isEmpty()
        || sourceStorageId == destinationStorageId)
        return report(false);

    if (const auto draftId = sourceDraftId(sourceStorageId, noteId); !draftId.isNull())
        return report(moveDraftTo(draftId, destinationStorageId, reorder, index));
    if (sourceStorageId == DraftManager::draftsStorageId()) {
        setError(Strings::tr("The draft identifier is invalid"));
        return report(false);
    }

    auto *manager = NoteManager::instance();
    const auto storage = manager->storage(sourceStorageId);
    observeJob(manager->loadNoteAsync(sourceStorageId, noteId, this), storage,
               [this, sourceStorageId, noteId, destinationStorageId, reorder, index, report](NoteLoadJob *job) {
        if (job->state() != StorageJob::Succeeded) {
            setError(job->error().message.isEmpty() ? Strings::tr("Failed to load the note for moving")
                                                    : job->error().message);
            report(false);
            return;
        }
        // Another view may have opened the source while the load was in flight.
        if (const auto draftId = sourceDraftId(sourceStorageId, noteId); !draftId.isNull()) {
            report(moveDraftTo(draftId, destinationStorageId, reorder, index));
            return;
        }
        QUuid draftId;
        const QUuid folderId = effectiveFolderId(job->result());
        if (const auto error = draftManager_->stageTransfer(job->result(), destinationStorageId, folderId, &draftId)) {
            setError(error.message);
            report(false);
            return;
        }
        trackPendingMove(draftId, reorder, index);
        if (!folderId.isNull())
            folderOperations_->prepareNativeFolderTree(destinationStorageId);
        report(true);
    });
    return true;
}

bool NoteOperationsController::moveDraftTo(const QUuid &draftId, const QString &destinationStorageId,
                                           const Reorder &reorder, int index)
{
    if (auto *editor = draftManager_->liveEditorForDraft(draftId)) {
        if (!retargetEditor(editor, destinationStorageId))
            return false;
    } else if (const auto error = draftManager_->moveDraft(draftId, destinationStorageId)) {
        setError(error.message);
        return false;
    }
    trackPendingMove(draftId, reorder, index);
    return true;
}

bool NoteOperationsController::retargetEditor(NoteEditor *editor, const QString &destinationStorageId)
{
    if (!editor || destinationStorageId.isEmpty())
        return false;
    if (editor->storageId() == destinationStorageId)
        return true;
    setError({});
    if (!editor->retargetStorage(destinationStorageId)) {
        setError(editor->errorString());
        return false;
    }
    finishPendingMove(editor->draftId(), {});
    if (!editor->folderId().isNull())
        folderOperations_->prepareNativeFolderTree(destinationStorageId);
    return true;
}

bool NoteOperationsController::copyNote(const QString &sourceStorageId, const QString &noteId,
                                        const QString &destinationStorageId)
{
    setError({});
    if (sourceStorageId.isEmpty() || noteId.isEmpty() || destinationStorageId.isEmpty()
        || sourceStorageId == destinationStorageId)
        return false;

    if (const auto draftId = sourceDraftId(sourceStorageId, noteId); !draftId.isNull())
        return copyDraftTo(draftId, destinationStorageId);

    auto *manager = NoteManager::instance();
    const auto storage = manager->storage(sourceStorageId);
    observeJob(manager->loadNoteAsync(sourceStorageId, noteId, this), storage,
               [this, sourceStorageId, noteId, destinationStorageId](NoteLoadJob *job) {
        if (job->state() != StorageJob::Succeeded) {
            setError(job->error().message.isEmpty() ? Strings::tr("Failed to load the note for copying")
                                                    : job->error().message);
            return;
        }
        if (const auto draftId = sourceDraftId(sourceStorageId, noteId); !draftId.isNull()) {
            copyDraftTo(draftId, destinationStorageId);
            return;
        }
        copySnapshot(job->result(), destinationStorageId);
    });
    return true;
}

bool NoteOperationsController::copyDraftTo(const QUuid &draftId, const QString &destinationStorageId)
{
    if (auto *editor = draftManager_->liveEditorForDraft(draftId)) {
        if (!editor->save()) {
            setError(editor->errorString());
            return false;
        }
        // A clean editor owns a lease but does not necessarily have a draft on disk.
        if (!editor->hasPersistedDraft())
            return copySnapshot(editor->note(), destinationStorageId, editor->folderUserOverride());
    }
    if (const auto error = draftManager_->copyDraft(draftId, destinationStorageId)) {
        setError(error.message);
        return false;
    }
    return true;
}

bool NoteOperationsController::copySnapshot(const Note &note, const QString &destinationStorageId, bool folderOverride)
{
    const QUuid folderId = effectiveFolderId(note);
    const auto error = draftManager_->stageStorageTransfer(note, destinationStorageId, folderId, nullptr,
                                                          folderOverride, DraftManager::TransferKind::Copy);
    if (error) {
        setError(error.message);
        return false;
    }
    if (!folderId.isNull())
        folderOperations_->prepareNativeFolderTree(destinationStorageId);
    return true;
}

bool NoteOperationsController::moveNotes(const QVariantList &notes, const QString &destinationStorageId,
                                         const QString &anchorNoteId, bool insertAfter)
{
    return startNoteMoves(notes, destinationStorageId, anchorNoteId, insertAfter, {});
}

bool NoteOperationsController::moveSelectedNotes(const QVariantList &notes, const QString &destinationStorageId,
                                                 MoveCompletion completion)
{
    if (movePreparationBusy_) {
        setError(Strings::tr("Another bulk note operation is still running"));
        return false;
    }
    return startNoteMoves(notes, destinationStorageId, {}, false, std::move(completion));
}

bool NoteOperationsController::startNoteMoves(const QVariantList &notes, const QString &destinationStorageId,
                                              const QString &anchorNoteId, bool insertAfter, MoveCompletion completion)
{
    if (notes.isEmpty() || destinationStorageId.isEmpty())
        return false;
    const auto destinationStorage = NoteManager::instance()->storage(destinationStorageId);
    if (!destinationStorage || !destinationStorage->canAcceptWrites()) {
        setError(Strings::tr("The destination storage is unavailable"));
        return false;
    }
    setError({});

    struct Source {
        QString storageId;
        QString noteId;
    };
    QList<Source> sources;
    QSet<QString> seen;
    for (const QVariant &value : notes) {
        const auto    note      = value.toMap();
        const QString storageId = note.value(QStringLiteral("storageId")).toString();
        const QString noteId    = note.value(QStringLiteral("noteId")).toString();
        const QString key       = storageId + QLatin1Char('\n') + noteId;
        if (storageId.isEmpty() || noteId.isEmpty() || seen.contains(key))
            continue;
        seen.insert(key);
        sources.append({ storageId, noteId });
    }
    if (sources.isEmpty())
        return false;

    const auto pendingMoveCount = std::count_if(sources.cbegin(), sources.cend(), [&](const Source &source) {
        return source.storageId != destinationStorageId;
    });
    const bool hasSameStorageNotes = pendingMoveCount < sources.size();
    if (!pendingMoveCount && completion)
        return false;

    Reorder reorder;
    if (destinationStorage->supportsNoteReordering()) {
        reorder = std::make_shared<PendingReorder>();
        reorder->storage = destinationStorage;
        reorder->pendingMoves = pendingMoveCount;
        if (!anchorNoteId.isEmpty()) {
            bool found = false;
            for (const auto &note : NoteManager::instance()->notesIndex()->notes(destinationStorageId)) {
                if (seen.contains(destinationStorageId + QLatin1Char('\n') + note.id()))
                    continue;
                if (note.id() == anchorNoteId) {
                    found = true;
                    if (insertAfter)
                        reorder->afterNoteId = note.id();
                    break;
                }
                reorder->afterNoteId = note.id();
            }
            if (!found) {
                setError(Strings::tr("The note used as the drop boundary is no longer available"));
                return false;
            }
        }
        for (const auto &source : std::as_const(sources))
            reorder->orderedNoteIds.append(source.storageId == destinationStorageId ? source.noteId : QString());
    }
    if (!pendingMoveCount)
        return !reorder || startStorageReorder(destinationStorage, reorder->orderedNoteIds, reorder->afterNoteId);

    struct Preparation {
        qsizetype    remaining { 0 };
        QString      firstError;
        QVariantList prepared;
    };
    std::shared_ptr<Preparation> preparation;
    if (completion) {
        preparation            = std::make_shared<Preparation>();
        preparation->remaining = pendingMoveCount;
        movePreparationBusy_   = true;
        emit movePreparationBusyChanged();
    }

    bool started = false;
    for (qsizetype i = 0; i < sources.size(); ++i) {
        const auto &source = sources.at(i);
        if (source.storageId == destinationStorageId)
            continue;

        std::function<void(bool, const QString &)> prepared;
        if (preparation) {
            prepared = [this, preparation, source, completion, pendingMoveCount](bool success, const QString &error) {
                if (success) {
                    preparation->prepared.append(QVariantMap {
                        { QStringLiteral("storageId"), source.storageId },
                        { QStringLiteral("noteId"), source.noteId },
                    });
                } else if (preparation->firstError.isEmpty()) {
                    preparation->firstError = error;
                }
                if (--preparation->remaining > 0)
                    return;
                const int failed = int(pendingMoveCount - preparation->prepared.size());
                if (failed) {
                    auto summary = Strings::tr("%n selected note(s) could not be queued for moving", nullptr, failed);
                    if (!preparation->firstError.isEmpty())
                        summary += QStringLiteral(": ") + preparation->firstError;
                    setError(summary);
                }
                completion(preparation->prepared);
                movePreparationBusy_ = false;
                emit movePreparationBusyChanged();
            };
        }
        started = moveNoteAt(source.storageId, source.noteId, destinationStorageId, reorder, int(i),
                             std::move(prepared)) || started;
    }
    return started || hasSameStorageNotes;
}

bool NoteOperationsController::startStorageReorder(NoteStorage *storage, const QStringList &noteIds,
                                                   const QString &afterNoteId)
{
    Q_ASSERT(storage && storage->supportsNoteReordering() && !noteIds.isEmpty());
    trackReorderJob(storage->reorderNotesAsync(noteIds, afterNoteId, this), storage);
    return true;
}

bool NoteOperationsController::reorderBetween(NoteStorage *storage, const QStringList &noteIds,
                                               const QDateTime &newer, const QDateTime &older)
{
    Q_ASSERT(storage && !noteIds.isEmpty());
    setError({});
    trackReorderJob(storage->reorderNotesBetweenAsync(noteIds, newer, older, this), storage);
    return true;
}

void NoteOperationsController::trackReorderJob(NoteReorderJob *job, NoteStorage *storage)
{
    observeJob(job, storage, [this](NoteReorderJob *finished) {
        if (finished->state() == StorageJob::Failed)
            setError(finished->error().message.isEmpty() ? Strings::tr("Failed to reorder the note")
                                                         : finished->error().message);
    });
}

void NoteOperationsController::completePendingReorderMove(const Reorder &reorder, int index,
                                                          const QString &destinationNoteId)
{
    if (!reorder)
        return;
    Q_ASSERT(index >= 0 && index < reorder->orderedNoteIds.size() && reorder->pendingMoves > 0);
    reorder->orderedNoteIds[index] = destinationNoteId;
    if (--reorder->pendingMoves)
        return;

    auto ids = reorder->orderedNoteIds;
    ids.removeAll(QString());
    if (reorder->storage && !ids.isEmpty())
        startStorageReorder(reorder->storage, ids, reorder->afterNoteId);
}

} // namespace AnyKeep
