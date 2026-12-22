#include "operations/controller.h"

#include "draftmanager.h"
#include "folderoperationscontroller.h"
#include "noteeditor.h"
#include "notemanager.h"
#include "notesindex.h"
#include "notestorage.h"
#include "notetransfercontroller.h"
#include "storagejob.h"

#include <QCoreApplication>
#include <QSet>
#include <QTimer>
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
                                          const QString &destinationStorageId, const QUuid &reorderBatchId,
                                          int reorderIndex, std::function<void(bool, const QString &)> prepared)
{
    const auto reportPrepared = [prepared = std::move(prepared)](bool success, const QString &error = {}) {
        if (prepared)
            prepared(success, error);
        return success;
    };
    if (sourceStorageId.isEmpty() || noteId.isEmpty() || destinationStorageId.isEmpty()
        || sourceStorageId == destinationStorageId) {
        return reportPrepared(false);
    }
    setError({});

    QUuid       pendingDraftId;
    NoteEditor *liveEditor = nullptr;
    if (sourceStorageId == DraftManager::draftsStorageId()) {
        pendingDraftId = QUuid(noteId);
        if (pendingDraftId.isNull()) {
            setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                        "The draft identifier is invalid"));
            return reportPrepared(false, errorString_);
        }
        liveEditor = draftManager_->liveEditorForDraft(pendingDraftId);
    } else {
        liveEditor         = draftManager_->liveEditorForNote(sourceStorageId, noteId);
        const auto pending = draftManager_->pendingDraftForNote(sourceStorageId, noteId);
        if (pending) {
            pendingDraftId = pending.value.id;
        } else {
            const QUuid presentedDraftId(noteId);
            const auto  presentedDraft = draftManager_->pendingDraft(presentedDraftId);
            if (presentedDraft && presentedDraft.value.storageId == sourceStorageId)
                pendingDraftId = presentedDraftId;
        }
    }

    if (!liveEditor && !pendingDraftId.isNull())
        liveEditor = draftManager_->liveEditorForDraft(pendingDraftId);

    // A live note has one canonical in-process model. Moving it is only a
    // persistence-target change for that model; no view closes and no second
    // destination editor/draft is created.
    if (liveEditor) {
        if (!retargetEditor(liveEditor, destinationStorageId))
            return reportPrepared(false, errorString_);
        trackPendingMove(liveEditor->draftId(), { reorderBatchId, reorderIndex, false });
        return reportPrepared(true);
    }

    // A persisted draft with no live view can be retargeted directly. Its
    // existing removeSource* fields make this restart-safe.
    if (!pendingDraftId.isNull()) {
        const auto error = draftManager_->moveDraft(pendingDraftId, destinationStorageId);
        if (error) {
            setError(error.message);
            return reportPrepared(false, error.message);
        }
        trackPendingMove(pendingDraftId, { reorderBatchId, reorderIndex, false });
        return reportPrepared(true);
    }

    auto      *manager = NoteManager::instance();
    const auto storage = manager->storage(sourceStorageId);
    auto      *job     = manager->loadNoteAsync(sourceStorageId, noteId, this);
    if (!job) {
        setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                    "Could not start loading the selected note"));
        return reportPrepared(false, errorString_);
    }
    beginOperation();
    const auto loaded = [this, job, sourceStorageId, noteId, destinationStorageId, reorderBatchId, reorderIndex,
                         reportPrepared]() {
        if (job->state() == StorageJob::Succeeded
            && (draftManager_->liveEditorForNote(sourceStorageId, noteId)
                || draftManager_->pendingDraftForNote(sourceStorageId, noteId))) {
            job->deleteLater();
            const bool started = moveNoteAt(sourceStorageId, noteId, destinationStorageId, reorderBatchId,
                                             reorderIndex, reportPrepared);
            if (!started)
                completePendingReorderMove(reorderBatchId, reorderIndex, {});
            endOperation();
            return;
        }
        bool    staged = false;
        QString error;
        if (job->state() == StorageJob::Succeeded) {
            staged = beginMove(job->result(), destinationStorageId, reorderBatchId, reorderIndex);
            if (!staged)
                error = errorString_;
        } else if (job->state() != StorageJob::Cancelled) {
            error = job->error().message.isEmpty()
                ? QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                              "Failed to load the note for moving")
                : job->error().message;
            setError(error);
        }
        if (!staged)
            completePendingReorderMove(reorderBatchId, reorderIndex, {});
        job->deleteLater();
        endOperation();
        reportPrepared(staged, error);
    };
    connect(job, &StorageJob::finished, this, loaded);
    if (job->isFinished()) {
        QTimer::singleShot(0, this, loaded);
    } else {
        observeStorageRemoval(job, storage);
    }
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
    if (sourceStorageId.isEmpty() || noteId.isEmpty() || destinationStorageId.isEmpty()
        || sourceStorageId == destinationStorageId) {
        return false;
    }
    setError({});

    QUuid pendingDraftId;
    if (sourceStorageId == DraftManager::draftsStorageId()) {
        pendingDraftId = QUuid(noteId);
    } else {
        const auto pending = draftManager_->pendingDraftForNote(sourceStorageId, noteId);
        if (pending) {
            pendingDraftId = pending.value.id;
        } else {
            const QUuid presentedDraftId(noteId);
            const auto  presentedDraft = draftManager_->pendingDraft(presentedDraftId);
            if (presentedDraft && presentedDraft.value.storageId == sourceStorageId)
                pendingDraftId = presentedDraftId;
        }
    }
    if (!pendingDraftId.isNull()) {
        if (auto *liveEditor = draftManager_->liveEditorForDraft(pendingDraftId)) {
            if (!liveEditor->save()) {
                setError(liveEditor->errorString());
                return false;
            }
        }
        const auto error = draftManager_->copyDraft(pendingDraftId, destinationStorageId);
        if (error) {
            setError(error.message);
            return false;
        }
        return true;
    }

    const auto stageAndPublish = [this, destinationStorageId](const Note &source, bool folderUserOverride = false) {
        QUuid draftId;
        if (!stageCopy(source, destinationStorageId, &draftId, folderUserOverride))
            return false;
        draftManager_->publishPending();
        return true;
    };

    if (auto *editor = draftManager_->liveEditorForNote(sourceStorageId, noteId)) {
        if (!editor->save()) {
            setError(editor->errorString());
            return false;
        }
        return stageAndPublish(editor->note(), editor->folderUserOverride());
    }

    auto *manager = NoteManager::instance();
    auto *job = manager->loadNoteAsync(sourceStorageId, noteId, this);
    if (!job) {
        setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                    "Could not start loading the selected note"));
        return false;
    }
    beginOperation();
    const auto finished = [this, job, sourceStorageId, noteId, destinationStorageId]() {
        if (job->state() != StorageJob::Succeeded) {
            if (job->state() != StorageJob::Cancelled)
                setError(job->error().message.isEmpty()
                    ? QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                                  "Failed to load the note for copying")
                                                        : job->error().message);
            job->deleteLater();
            endOperation();
            return;
        }
        if (draftManager_->liveEditorForNote(sourceStorageId, noteId)
            || draftManager_->pendingDraftForNote(sourceStorageId, noteId)) {
            job->deleteLater();
            copyNote(sourceStorageId, noteId, destinationStorageId);
            endOperation();
            return;
        }
        const Note source = job->result();
        job->deleteLater();
        QUuid draftId;
        if (stageCopy(source, destinationStorageId, &draftId))
            draftManager_->publishPending();
        endOperation();
    };
    connect(job, &StorageJob::finished, this, finished);
    if (job->isFinished())
        QTimer::singleShot(0, this, finished);
    else
        observeStorageRemoval(job, manager->storage(sourceStorageId));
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
        setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                    "Another bulk note operation is still running"));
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
        setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                    "The destination storage is unavailable"));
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

    const bool  reorderSupported = destinationStorage->supportsNoteReordering();
    const auto  indexed          = NoteManager::instance()->notesIndex()->notes(destinationStorageId);
    QList<Note> remaining;
    remaining.reserve(indexed.size());
    for (const auto &note : indexed) {
        const QString key = destinationStorageId + QLatin1Char('\n') + note.id();
        if (!seen.contains(key))
            remaining.append(note);
    }

    QString afterNoteId;
    if (reorderSupported) {
        qsizetype insertionIndex = 0;
        if (!anchorNoteId.isEmpty()) {
            const auto anchor = std::find_if(remaining.cbegin(), remaining.cend(),
                                             [&anchorNoteId](const Note &note) { return note.id() == anchorNoteId; });
            if (anchor == remaining.cend()) {
                setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                            "The note used as the drop boundary is no longer available"));
                return false;
            }
            insertionIndex = std::distance(remaining.cbegin(), anchor) + (insertAfter ? 1 : 0);
        }
        if (insertionIndex > 0)
            afterNoteId = remaining.at(insertionIndex - 1).id();
    }

    int sameStorageCount = 0;
    int pendingMoveCount = 0;
    for (const auto &source : std::as_const(sources)) {
        if (source.storageId == destinationStorageId)
            ++sameStorageCount;
        else
            ++pendingMoveCount;
    }

    if (pendingMoveCount == 0) {
        if (completion)
            return false;
        if (!reorderSupported)
            return true;
        QStringList noteIds;
        noteIds.reserve(sources.size());
        for (const auto &source : std::as_const(sources))
            noteIds.append(source.noteId);
        return startStorageReorder(destinationStorage, noteIds, afterNoteId);
    }

    QUuid reorderBatchId;
    if (reorderSupported) {
        reorderBatchId = QUuid::createUuid();
        PendingReorder batch;
        batch.storage      = destinationStorage;
        batch.afterNoteId  = afterNoteId;
        batch.pendingMoves = pendingMoveCount;
        batch.orderedNoteIds.reserve(sources.size());
        for (const auto &source : std::as_const(sources)) {
            batch.orderedNoteIds.append(source.storageId == destinationStorageId ? source.noteId : QString());
        }
        pendingReorders_.insert(reorderBatchId, std::move(batch));
    }

    struct Preparation {
        int          remaining { 0 };
        int          failed { 0 };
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
            prepared = [this, preparation, source, completion](bool success, const QString &error) {
                if (success) {
                    preparation->prepared.append(QVariantMap {
                        { QStringLiteral("storageId"), source.storageId },
                        { QStringLiteral("noteId"), source.noteId },
                    });
                } else {
                    ++preparation->failed;
                    if (preparation->firstError.isEmpty())
                        preparation->firstError = error;
                }
                if (--preparation->remaining > 0)
                    return;
                if (preparation->failed > 0) {
                    auto summary
                        = QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                                    "%n selected note(s) could not be queued for moving", nullptr, preparation->failed);
                    if (!preparation->firstError.isEmpty())
                        summary += QStringLiteral(": ") + preparation->firstError;
                    setError(summary);
                }
                completion(preparation->prepared);
                movePreparationBusy_ = false;
                emit movePreparationBusyChanged();
            };
        }
        const bool moveStarted = moveNoteAt(source.storageId, source.noteId, destinationStorageId, reorderBatchId,
                                            int(i), std::move(prepared));
        started                = moveStarted || started;
        if (!moveStarted)
            completePendingReorderMove(reorderBatchId, int(i), {});
    }
    return started || sameStorageCount > 0;
}

bool NoteOperationsController::startStorageReorder(NoteStorage *storage, const QStringList &noteIds,
                                                   const QString &afterNoteId)
{
    if (!storage || noteIds.isEmpty())
        return false;
    if (!storage->supportsNoteReordering())
        return true;
    beginOperation();
    trackReorderJob(storage->reorderNotesAsync(noteIds, afterNoteId, this), storage);
    return true;
}

bool NoteOperationsController::reorderBetween(NoteStorage *storage, const QStringList &noteIds,
                                               const QDateTime &newer, const QDateTime &older)
{
    if (!storage)
        return false;
    setError({});
    beginOperation();
    trackReorderJob(storage->reorderNotesBetweenAsync(noteIds, newer, older, this), storage);
    return true;
}

void NoteOperationsController::trackReorderJob(NoteReorderJob *job, NoteStorage *storage)
{
    if (!job) {
        setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController", "Failed to reorder the note"));
        endOperation();
        return;
    }
    const auto finished = [this, job]() {
        if (job->state() != StorageJob::Succeeded && job->state() != StorageJob::Cancelled) {
            setError(job->error().message.isEmpty()
                ? QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                              "Failed to reorder the note")
                : job->error().message);
        }
        job->deleteLater();
        endOperation();
    };
    connect(job, &StorageJob::finished, this, finished);
    if (job->isFinished())
        QTimer::singleShot(0, this, finished);
    else
        observeStorageRemoval(job, storage);
}

void NoteOperationsController::completePendingReorderMove(const QUuid &batchId, int index,
                                                          const QString &destinationNoteId)
{
    if (batchId.isNull())
        return;
    auto it = pendingReorders_.find(batchId);
    if (it == pendingReorders_.end())
        return;
    if (index >= 0 && index < it->orderedNoteIds.size())
        it->orderedNoteIds[index] = destinationNoteId;
    it->pendingMoves = qMax(0, it->pendingMoves - 1);
    if (it->pendingMoves > 0)
        return;

    const auto  batch = pendingReorders_.take(batchId);
    QStringList reorderedIds;
    reorderedIds.reserve(batch.orderedNoteIds.size());
    for (const auto &noteId : batch.orderedNoteIds) {
        if (!noteId.isEmpty())
            reorderedIds.append(noteId);
    }
    if (!reorderedIds.isEmpty() && batch.storage)
        startStorageReorder(batch.storage, reorderedIds, batch.afterNoteId);
}

bool NoteOperationsController::stageCopy(const Note &source, const QString &destinationStorageId, QUuid *draftId,
                                         bool folderUserOverride)
{
    auto destinationStorage = NoteManager::instance()->storage(destinationStorageId);
    if (source.isNull() || !destinationStorage || !destinationStorage->canAcceptWrites()) {
        setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                    "The destination storage is unavailable"));
        return false;
    }
    const auto   formats           = destinationStorage->availableFormats();
    Note::Format destinationFormat = source.format();
    if (!formats.contains(destinationFormat)) {
        const QList<Note::Format> conversionPreference {
            Note::Markdown,
            Note::PlainText,
            Note::Html,
        };
        const auto supported = std::ranges::find_if(
            conversionPreference, [&formats](Note::Format format) { return formats.contains(format); });
        if (supported == conversionPreference.cend()) {
            setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                        "The destination storage does not support this note format"));
            return false;
        }
        destinationFormat = *supported;
    }
    if (!source.media().isEmpty() && !destinationStorage->supportsMedia()) {
        setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                    "The destination storage does not support note attachments"));
        return false;
    }

    Note destination = destinationStorage->createNote();
    if (destination.isNull()) {
        setError(QCoreApplication::translate("AnyKeep::NotesWorkspaceController",
                                    "Could not create the destination note"));
        return false;
    }
    const QString title = NoteTransferController::convertTextFormat(source.title(), source.format(), destinationFormat);
    const QString body  = NoteTransferController::convertTextFormat(source.text(), source.format(), destinationFormat);
    destination.setTitle(title);
    destination.setText(body, destinationFormat);
    destination.setTags(source.tags());
    destination.setFolderId(effectiveFolderId(source));
    destination.setMedia(source.media());

    auto       *drafts   = draftManager_;
    const QUuid stagedId = drafts->acquireEditingSession(destination);
    const auto  saveError
        = drafts->saveEditing(stagedId, destination, title, body, destinationFormat, folderUserOverride);
    if (saveError) {
        drafts->releaseEditingSession(stagedId);
        setError(saveError.message);
        return false;
    }
    if (!destination.folderId().isNull())
        folderOperations_->prepareNativeFolderTree(destinationStorage->systemName());
    const auto readyError = drafts->markReady(stagedId);
    drafts->releaseEditingSession(stagedId);
    if (readyError) {
        drafts->discard(stagedId);
        setError(readyError.message);
        return false;
    }

    if (draftId)
        *draftId = stagedId;
    return true;
}

bool NoteOperationsController::stageDurableMove(const Note &source, const QString &destinationStorageId,
                                                 QUuid *draftId)
{
    const QUuid folderId = effectiveFolderId(source);
    const auto  error
        = draftManager_->stageTransfer(source, destinationStorageId, folderId, draftId);
    if (error) {
        setError(error.message);
        return false;
    }
    if (!folderId.isNull())
        folderOperations_->prepareNativeFolderTree(destinationStorageId);
    return true;
}

bool NoteOperationsController::beginMove(const Note &source, const QString &destinationStorageId,
                                         const QUuid &reorderBatchId, int reorderIndex)
{
    QUuid draftId;
    if (!stageDurableMove(source, destinationStorageId, &draftId))
        return false;
    trackPendingMove(draftId, { reorderBatchId, reorderIndex, true });
    draftManager_->publishPending();
    return true;
}

} // namespace AnyKeep
