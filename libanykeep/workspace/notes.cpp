#include "notesworkspacecontroller.h"
#include "operations/controller.h"

#include "draftmanager.h"
#include "foldercatalogmanager.h"
#include "foldernotesmodel.h"
#include "folderoperationscontroller.h"
#include "noteeditor.h"
#include "notelink.h"
#include "notemanager.h"
#include "notesindex.h"
#include "notesmodel.h"
#include "notessearchmodel.h"
#include "notestorage.h"
#include "notetransfercontroller.h"
#include "recentnotesmodel.h"
#include "storagejob.h"
#include "storageprioritymodel.h"
#include "utils.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QMimeData>
#include <QSet>
#include <QSettings>
#include <QTimer>
#include <algorithm>
#include <limits>
#include <utility>

namespace AnyKeep {

Q_LOGGING_CATEGORY(logWorkspaceRecycle, "anykeep.workspace.recycle")

namespace {
QString diagnosticNoteId(const QString &noteId)
{
    return noteId.size() > 16 ? noteId.left(16) + QStringLiteral("…") : noteId;
}
}

bool NotesWorkspaceController::copyNoteLink(const QString &storageId, const QString &noteId)
{
    const auto note = NoteLink::lookup(storageId, noteId);
    auto *clipboard = QGuiApplication::clipboard();
    if (note.isNull() || !clipboard) {
        setError(tr("Cannot copy a link until the note is available in its storage."));
        return false;
    }
    const auto href = NoteLink::url(storageId, noteId);
    const auto title = note.displayTitle().simplified();
    auto *mime = new QMimeData;
    mime->setText(href);
    mime->setData(QString::fromLatin1(NoteTransferController::MarkdownMimeType),
                  NoteLink::markdown(title, href).toUtf8());
    mime->setHtml(QStringLiteral("<a href=\"%1\">%2</a>").arg(href.toHtmlEscaped(),
                  title.isEmpty() ? QStringLiteral("AnyKeep") : title.toHtmlEscaped()));
    clipboard->setMimeData(mime);
    setError({});
    return true;
}

bool NotesWorkspaceController::openLinkedNote(const QString &storageId, const QString &noteId)
{
    if (busy() || !currentEditor_ || NoteLink::lookup(storageId, noteId).isNull())
        return false;
    if (currentStorageId() == storageId && currentNoteId() == noteId)
        return true;
    auto history = linkHistory_;
    if (!currentNoteId().isEmpty())
        history.append(qMakePair(currentStorageId(), currentNoteId()));
    else if (!currentEditor_->draftId().isNull())
        history.append(qMakePair(DraftManager::draftsStorageId(), currentEditor_->draftId().toString(QUuid::WithoutBraces)));
    // Switching releases the previous editor. Restore history only after a
    // successful switch, never on a cancelled or failed asynchronous load.
    return openNote(storageId, noteId, [this, history](bool opened) {
        if (opened)
            linkHistory_ = history;
    });
}

void NotesWorkspaceController::returnToPreviousNote()
{
    if (busy() || linkHistory_.isEmpty())
        return;
    auto history = linkHistory_;
    const auto target = history.takeLast();
    openNote(target.first, target.second, [this, history, target](bool opened) {
        if (opened)
            linkHistory_ = history;
        else if (!linkHistory_.isEmpty() && linkHistory_.last() == target)
            linkHistory_.removeLast();
    });
}

bool NotesWorkspaceController::openNote(const QString &storageId, const QString &noteId)
{
    return openNote(storageId, noteId, {});
}

bool NotesWorkspaceController::openNote(const QString &storageId, const QString &noteId,
                                        std::function<void(bool)> completion)
{
    const auto done = [completion](bool ok) {
        if (completion)
            completion(ok);
        return ok;
    };
    if (storageId.isEmpty() || noteId.isEmpty())
        return done(false);

    QUuid   draftId;
    QString effectiveStorageId = storageId;
    QString effectiveNoteId    = noteId;

    if (storageId == DraftManager::draftsStorageId()) {
        draftId = QUuid(noteId);
        if (draftId.isNull()) {
            setError(tr("The draft identifier is invalid"));
            return done(false);
        }
        if (currentEditor_ && currentEditor_->draftId() == draftId)
            return done(true);
        const auto resumed = draftManager_->resumeNoteForEditingDraft(draftId);
        if (!resumed) {
            setError(resumed.error.message.isEmpty() ? tr("The draft is no longer available") : resumed.error.message);
            return done(false);
        }
        if (!openNote(resumed.value, draftId)) {
            setError(tr("The draft could not be opened"));
            return done(false);
        }
        return done(true);
    } else {
        if (currentEditor_ && currentEditor_->storageId() == storageId && currentEditor_->noteId() == noteId)
            return done(true);
        auto pending = draftManager_->pendingDraftForNote(storageId, noteId);
        if (!pending) {
            const QUuid presentedDraftId(noteId);
            auto        presentedDraft = draftManager_->pendingDraft(presentedDraftId);
            if (presentedDraft && presentedDraft.value.storageId == storageId)
                pending = std::move(presentedDraft);
        }
        if (pending) {
            draftId = pending.value.id;
            const auto resumed = draftManager_->resumeNoteForEditingDraft(draftId);
            if (!resumed) {
                setError(resumed.error.message.isEmpty() ? tr("The pending draft could not be opened")
                                                         : resumed.error.message);
                return done(false);
            }
            if (!openNote(resumed.value, draftId)) {
                setError(tr("The pending draft could not be opened"));
                return done(false);
            }
            return done(true);
        }
    }

    if (loadJob_)
        loadJob_->cancel();

    setError({});
    setLoading(true);
    auto *job = NoteManager::instance()->loadNoteAsync(effectiveStorageId, effectiveNoteId, this);
    loadJob_  = job;
    Q_ASSERT(job);
    const auto finish = [this, job, draftId, done]() {
        if (loadJob_ != job) {
            job->deleteLater();
            done(false);
            return;
        }
        loadJob_.clear();
        setLoading(false);
        if (job->state() != StorageJob::Succeeded) {
            if (job->state() != StorageJob::Cancelled)
                setError(job->error().message.isEmpty() ? tr("Failed to load note") : job->error().message);
            job->deleteLater();
            done(false);
            return;
        }
        const Note loaded = job->result();
        job->deleteLater();
        const bool opened = openNote(loaded, draftId);
        if (!opened)
            setError(errorString_.isEmpty() ? tr("Could not switch to the selected note") : errorString_);
        done(opened);
    };
    if (job->isFinished())
        finish();
    else {
        connect(job, &StorageJob::finished, this, finish);
        connect(NoteManager::instance(), &NoteManager::storageRemoved, job,
                [job, storageId = effectiveStorageId](NoteStorage::Ptr removed) {
                    if (removed && removed->systemName() == storageId)
                        job->fail({ StorageError::Unavailable, tr("The source storage is unavailable"), false });
                });
    }
    return true;
}

void NotesWorkspaceController::cancelPendingOpen()
{
    if (!loadJob_)
        return;
    auto *job = loadJob_.data();
    loadJob_.clear();
    disconnect(job, nullptr, this, nullptr);
    job->cancel();
    job->deleteLater();
    setLoading(false);
}

bool NotesWorkspaceController::openNote(const Note &note, const QUuid &draftId)
{
    if (note.isNull())
        return false;
    if (currentEditor_ && !closeCurrentNote())
        return false;
    auto editorNote = note;
    editorNote.setFolderId(effectiveFolderId(note));
    auto *editor = draftManager_->acquireEditor(editorNote, draftId);
    if (!editor) {
        setError(tr("Could not acquire the shared note model"));
        return false;
    }
    setCurrentEditor(editor);
    setError({});
    return true;
}

bool NotesWorkspaceController::createNote(const QString &storageId) { return createNoteInFolder({}, storageId); }

bool NotesWorkspaceController::createNoteInFolder(const QString &folderIdText, const QString &storageId)
{
    QUuid folderId;
    if (!parseFolderId(folderIdText, &folderId))
        return false;
    if (!folderId.isNull() && (!ensureFolderCatalogAvailable() || !folderCatalogManager_->catalog().folder(folderId))) {
        if (folderCatalogManager_ && folderCatalogManager_->isAvailable())
            setError(tr("The selected folder no longer exists"));
        return false;
    }

    auto storage
        = storageId.isEmpty() ? NoteManager::instance()->defaultStorage() : NoteManager::instance()->storage(storageId);
    if (!storage || !storage->canAcceptWrites()) {
        setError(tr("No writable note storage is available"));
        return false;
    }
    auto note = storage->createNote();
    if (note.isNull()) {
        setError(tr("Could not create a note"));
        return false;
    }
    note.setFolderId(folderId);
    if (!openNote(note))
        return false;
    if (!folderId.isNull()) {
        currentEditor_->setFolderUserOverride();
        folderOperations_->prepareNativeFolderTree(storage->systemName());
    }
    return true;
}

bool NotesWorkspaceController::saveCurrentNote()
{
    if (!currentEditor_)
        return true;
    if (!currentEditor_->save()) {
        setError(currentEditor_->errorString());
        return false;
    }
    return true;
}

bool NotesWorkspaceController::closeCurrentNote()
{
    if (!currentEditor_)
        return true;
    if (!currentEditor_->close()) {
        setError(currentEditor_->errorString());
        return false;
    }
    clearCurrentEditor();
    draftManager_->publishPending();
    return true;
}

bool NotesWorkspaceController::reloadCurrentNote()
{
    if (!currentEditor_ || currentEditor_->isDirty())
        return false;
    if (!currentEditor_->reloadNewerDraft())
        return false;
    emit currentTitleChanged();
    return true;
}

bool NotesWorkspaceController::changeMediaOwner(const QString &storageId, const QString &noteId,
                                                const QString &attachmentId, const QString &kind,
                                                const QString &identity, bool deleteWholeNote)
{
    const QUuid attachment(attachmentId);
    if (busy() || storageId.isEmpty() || noteId.isEmpty() || attachment.isNull())
        return false;
    const bool alreadyOpen = currentEditor_ && (storageId == DraftManager::draftsStorageId()
        ? currentEditor_->draftId() == QUuid(noteId)
        : currentEditor_->storageId() == storageId && currentEditor_->noteId() == noteId);
    if (currentEditor_ && !alreadyOpen) {
        setError(tr("Close the current note before changing another note's attachments"));
        return false;
    }
    setError({});
    beginEditorOperation();
    return openNote(storageId, noteId, [this, storageId, noteId, attachment, kind, identity, deleteWholeNote,
                                        alreadyOpen](bool opened) {
        if (opened && currentEditor_) {
            const bool sameNote = storageId == DraftManager::draftsStorageId()
                ? currentEditor_->draftId() == QUuid(noteId)
                : currentEditor_->storageId() == storageId
                    && (currentEditor_->noteId() == noteId || currentEditor_->draftId() == QUuid(noteId));
            const auto note = currentEditor_->note();
            const auto media = currentEditor_->media();
            const bool matches = sameNote
                && note.text().contains(attachment.toString(QUuid::WithoutBraces), Qt::CaseInsensitive)
                && std::any_of(media.cbegin(), media.cend(), [&](const MediaReference &reference) {
                    if (reference.id != attachment)
                        return false;
                    const auto blob = kind == QLatin1String("poster") ? reference.posterBlobId : reference.blobId;
                    return (kind != QLatin1String("blob") && kind != QLatin1String("poster"))
                        || QString::fromLatin1(blob.toHex()) == identity;
                });
            if (!matches) {
                setError(tr("The attachment is no longer in the note. Refresh the media owners list."));
            } else if (deleteWholeNote) {
                deleteNote(storageId, noteId);
            } else if (!currentEditor_->removeAttachmentById(attachment)) {
                setError(currentEditor_->errorString());
            } else if (!currentEditor_->save()) {
                setError(currentEditor_->errorString());
                endEditorOperation();
                return;
            }
            if (!alreadyOpen && currentEditor_) {
                const auto error = errorString_;
                if (closeCurrentNote() && !error.isEmpty())
                    setError(error);
            }
        }
        endEditorOperation();
    });
}

bool NotesWorkspaceController::deleteNote(const QString &storageId, const QString &noteId)
{
    if (storageId.isEmpty() || noteId.isEmpty())
        return false;
    setError({});

    QUuid       pendingDraftId;
    DraftRecord pendingRecord;
    bool        hasPendingRecord = false;
    if (storageId == DraftManager::draftsStorageId()) {
        pendingDraftId = QUuid(noteId);
        if (pendingDraftId.isNull()) {
            setError(tr("The draft identifier is invalid"));
            return false;
        }
        const auto pending = draftManager_->pendingDraft(pendingDraftId);
        if (pending) {
            pendingRecord    = pending.value;
            hasPendingRecord = true;
        }
    } else {
        auto pending = draftManager_->pendingDraftForNote(storageId, noteId);
        if (!pending) {
            const QUuid presentedDraftId(noteId);
            const auto  presentedDraft = draftManager_->pendingDraft(presentedDraftId);
            if (presentedDraft && presentedDraft.value.storageId == storageId)
                pending = presentedDraft;
        }
        if (pending) {
            pendingDraftId   = pending.value.id;
            pendingRecord    = pending.value;
            hasPendingRecord = true;
        }
    }

    auto closeError = storageId == DraftManager::draftsStorageId()
        ? draftManager_->discardEditingSessionsForDraft(pendingDraftId)
        : draftManager_->discardEditingSessionsForNote(storageId, noteId);
    if (!closeError && storageId != DraftManager::draftsStorageId() && !pendingDraftId.isNull()
        && draftManager_->editingSessionCount(pendingDraftId) > 0) {
        closeError = draftManager_->discardEditingSessionsForDraft(pendingDraftId);
    }
    if (closeError) {
        setError(closeError.message);
        return false;
    }

    if (!pendingDraftId.isNull()) {
        // DraftManager owns the persistent transfer state machine. A
        // post-ACK transfer can temporarily have both a destination object and
        // an undeleted source; queueDraftDeletion() turns every such identity
        // into a durable Delete record before dropping the transfer draft.
        const auto error = draftManager_->queueDraftDeletion(pendingDraftId);
        if (error) {
            setError(error.message);
            return false;
        }

        if (hasPendingRecord) {
            if (!pendingRecord.storageId.isEmpty() && !pendingRecord.remoteNoteId.isEmpty())
                removeNoteTrashUndo(pendingRecord.storageId, pendingRecord.remoteNoteId);
            if (!pendingRecord.removeSourceStorageId.isEmpty() && !pendingRecord.removeSourceNoteId.isEmpty())
                removeNoteTrashUndo(pendingRecord.removeSourceStorageId, pendingRecord.removeSourceNoteId);
        }
        draftManager_->publishPending();
        return true;
    }

    const auto error = draftManager_->queueRemoval(storageId, noteId);
    if (error) {
        setError(error.message);
        return false;
    }
    removeNoteTrashUndo(storageId, noteId);
    draftManager_->publishPending();
    return true;
}

bool NotesWorkspaceController::trashNote(const QString &storageId, const QString &noteId)
{
    if (storageId.isEmpty())
        return false;
    setError({});
    qCInfo(logWorkspaceRecycle) << "Recycle requested: storage=" << storageId
                                << "note=" << diagnosticNoteId(noteId)
                                << "editorActive=" << bool(currentEditor_);

    // Drafts-list deletion is intentionally permanent rather than a folder
    // recycle operation; keep its existing semantics.
    if (storageId == DraftManager::draftsStorageId()) {
        if (noteId.isEmpty())
            return false;
        return deleteNote(storageId, noteId);
    }

    if (!ensureFolderCatalogAvailable())
        return false;

    QUuid knownDraftId;
    if (currentEditor_) {
        const bool currentIdentity = currentEditor_->storageId() == storageId
            && currentEditor_->noteId() == noteId;
        const bool unpublishedCurrent
            = noteId.isEmpty() && currentEditor_->storageId() == storageId && currentEditor_->noteId().isEmpty();
        const bool presentedCurrent = QUuid(noteId) == currentEditor_->draftId();
        if (currentIdentity || unpublishedCurrent || presentedCurrent)
            knownDraftId = currentEditor_->draftId();
    }

    const auto prepared
        = draftManager_->prepareForRecycle(storageId, noteId, FolderCatalog::recycleBinId(), knownDraftId);
    if (!prepared) {
        qCWarning(logWorkspaceRecycle) << "Recycle preparation failed:" << prepared.error.message;
        setError(prepared.error.message);
        return false;
    }
    qCInfo(logWorkspaceRecycle) << "Recycle prepared: storage=" << prepared.value.storageId
                                << "note=" << diagnosticNoteId(prepared.value.noteId)
                                << "draft=" << prepared.value.draftId.toString(QUuid::WithoutBraces);

    const auto recycleStorageId = prepared.value.storageId;
    const auto recycleNoteId    = prepared.value.noteId;
    if (recycleStorageId.isEmpty() || recycleNoteId.isEmpty()) {
        qCInfo(logWorkspaceRecycle) << "Unpublished local draft discarded by recycle request";
        draftManager_->publishPending();
        return true; // An unpublished local draft was simply discarded.
    }

    const QUuid previousFolderId(folderIdForNote(recycleStorageId, recycleNoteId));
    QString     title;
    for (const auto &note : NoteManager::instance()->notesIndex()->notes(recycleStorageId)) {
        if (note.id() == recycleNoteId) {
            title = note.title();
            break;
        }
    }

    if (const auto error
        = folderCatalogManager_->recycleNote(recycleStorageId, recycleNoteId, previousFolderId)) {
        qCWarning(logWorkspaceRecycle) << "Local folder-catalog recycle commit failed:" << error.message;
        // prepareForRecycle() has already retired every editing view. Revert
        // the staging folder and make the intact draft publishable again so a
        // failed catalog commit cannot strand it forever in Editing.
        if (!prepared.value.draftId.isNull()) {
            if (const auto revertError
                = draftManager_->setDraftFolder(prepared.value.draftId, previousFolderId, true)) {
                qCWarning(logWorkspaceRecycle) << "Could not restore draft folder after recycle failure:"
                                               << revertError.message;
            } else if (const auto retryError = draftManager_->retryDraftNow(prepared.value.draftId)) {
                qCWarning(logWorkspaceRecycle) << "Could not requeue draft after recycle failure:"
                                               << retryError.message;
            }
        }
        setError(error.message);
        return false;
    }
    qCInfo(logWorkspaceRecycle) << "Local recycle catalog committed: storage=" << recycleStorageId
                                << "note=" << diagnosticNoteId(recycleNoteId);

    trashUndoEntries_.append({ TrashUndoEntry::NoteTrash, recycleStorageId, recycleNoteId, title, {} });
    emit trashUndoChanged();

    if (!folderOperations_->publishRecycledNote(*draftManager_, recycleStorageId, recycleNoteId,
                                                prepared.value.draftId)) {
        setError(folderOperations_->errorString());
        return false;
    }
    qCInfo(logWorkspaceRecycle) << "Recycle accepted locally; remote acknowledgement may still be pending";
    return true;
}

bool NotesWorkspaceController::restoreRecycledNote(const QString &storageId, const QString &noteId)
{
    if (storageId.isEmpty() || noteId.isEmpty() || !ensureFolderCatalogAvailable())
        return false;
    setError({});
    const auto restored = folderCatalogManager_->restoreRecycledNote(storageId, noteId);
    if (!restored) {
        setError(restored.error.message);
        return false;
    }
    const bool accepted = folderOperations_->assignNoteFolder(storageId, noteId, restored.value, true);
    removeNoteTrashUndo(storageId, noteId);
    return accepted;
}

bool NotesWorkspaceController::emptyRecycleBin()
{
    if (!ensureFolderCatalogAvailable())
        return false;
    setError({});

    QList<QPair<QString, QString>> recycledNotes;
    for (const auto &assignment : folderCatalogManager_->catalog().snapshot().assignments) {
        if (!assignment.tombstone && FolderCatalog::isRecycleBinId(assignment.folderId))
            recycledNotes.append({ assignment.storageId, assignment.noteId });
    }

    for (const auto &[storageId, noteId] : recycledNotes) {
        if (!deleteNote(storageId, noteId))
            return false;
    }
    return true;
}

bool NotesWorkspaceController::isRecycledNote(const QString &storageId, const QString &noteId) const
{
    return operations_->isRecycledNote(storageId, noteId);
}

bool NotesWorkspaceController::askBeforePermanentDelete() const
{
    return QSettings().value(QStringLiteral("ui.ask-on-delete"), true).toBool();
}

void NotesWorkspaceController::setAskBeforePermanentDelete(bool enabled)
{
    QSettings().setValue(QStringLiteral("ui.ask-on-delete"), enabled);
}

void NotesWorkspaceController::openStorageSettings(const QString &storageId)
{
    const auto storage = NoteManager::instance()->storage(storageId);
    if (storage && storage->isConfigurable())
        emit storageSettingsRequested(storageId);
}

void NotesWorkspaceController::refresh() { notesModel_->refresh(); }

bool NotesWorkspaceController::openStandalone(const QString &storageId, const QString &noteId)
{
    if (storageId.isEmpty() || noteId.isEmpty())
        return false;
    emit openStandaloneRequested(storageId, noteId);
    return true;
}

bool NotesWorkspaceController::openCurrentStandalone()
{
    if (!currentEditor_ || currentEditor_->storageId().isEmpty() || currentEditor_->noteId().isEmpty())
        return false;
    if (!saveCurrentNote())
        return false;
    return openStandalone(currentEditor_->storageId(), currentEditor_->noteId());
}

} // namespace AnyKeep
