#include "notesworkspacecontroller.h"

#include "noteeditor.h"
#include "notemanager.h"
#include "notesmodel.h"
#include "notestorage.h"
#include "operations/controller.h"
#include "recentnotesmodel.h"
#include "storageprioritymodel.h"

#include <QSet>

namespace AnyKeep {

bool NotesWorkspaceController::moveNote(const QString &sourceStorageId, const QString &noteId,
                                        const QString &destinationStorageId)
{
    setError({});
    return operations_->moveNote(sourceStorageId, noteId, destinationStorageId);
}

bool NotesWorkspaceController::moveCurrentNote(const QString &destinationStorageId)
{
    setError({});
    return operations_->retargetEditor(currentEditor_.data(), destinationStorageId);
}

bool NotesWorkspaceController::copyNote(const QString &sourceStorageId, const QString &noteId,
                                        const QString &destinationStorageId)
{
    setError({});
    return operations_->copyNote(sourceStorageId, noteId, destinationStorageId);
}

bool NotesWorkspaceController::moveNotes(const QVariantList &notes, const QString &destinationStorageId,
                                         const QString &anchorNoteId, bool insertAfter)
{
    setError({});
    return operations_->moveNotes(notes, destinationStorageId, anchorNoteId, insertAfter);
}

bool NotesWorkspaceController::moveSelectedNotes(const QVariantList &notes, const QString &destinationStorageId)
{
    setError({});
    return operations_->moveSelectedNotes(notes, destinationStorageId,
        [workspace = QPointer<NotesWorkspaceController>(this)](const QVariantList &prepared) {
            if (workspace)
                emit workspace->noteMovesPrepared(prepared);
        });
}

bool NotesWorkspaceController::reorderRecentNotes(const QVariantList &notes, const QString &anchorStorageId,
                                                  const QString &anchorNoteId, bool insertAfter)
{
    if (notes.isEmpty() || anchorStorageId.isEmpty() || anchorNoteId.isEmpty()) {
        setError(tr("The note used as the drop boundary is no longer available"));
        return false;
    }

    const auto    sourceStorageId = notes.first().toMap().value(QStringLiteral("storageId")).toString();
    QSet<QString> selected;
    for (const QVariant &value : notes) {
        const auto note = value.toMap();
        if (note.value(QStringLiteral("storageId")).toString() != sourceStorageId) {
            setError(tr("Select notes from one storage to reorder them together"));
            return false;
        }
        selected.insert(note.value(QStringLiteral("noteId")).toString());
    }

    const auto storage = NoteManager::instance()->storage(sourceStorageId);
    if (!storage || !storage->supportsNoteReordering()) {
        setError(tr("This storage does not support manual note ordering"));
        return false;
    }
    if (!storage->canAcceptWrites()) {
        setError(tr("The note storage is unavailable"));
        return false;
    }

    // Drafts and favorites sort ahead of ordinary notes regardless of time.
    const auto orderGroup = [](const QModelIndex &index) {
        if (index.data(NotesModel::PendingDraftRole).toBool())
            return 2;
        return int(index.data(NotesModel::FavoriteRole).toBool());
    };
    QStringList        noteIds;
    QList<QModelIndex> remaining;
    int                insertion      = -1;
    int                sourceGroup    = -1;
    int                firstSourceRow = -1;
    bool               contiguous     = true;
    for (int row = 0; row < recentNotesModel_->rowCount(); ++row) {
        const auto index     = recentNotesModel_->index(row, 0);
        const auto storageId = index.data(NotesModel::StorageIdRole).toString();
        const auto noteId    = index.data(NotesModel::NoteIdRole).toString();
        if (storageId == sourceStorageId && selected.contains(noteId)) {
            const int group = orderGroup(index);
            if (group == 2 || (sourceGroup != -1 && group != sourceGroup)) {
                setError(tr("Only saved notes with the same favorite status can be reordered together"));
                return false;
            }
            if (firstSourceRow == -1)
                firstSourceRow = row;
            contiguous  = contiguous && row == firstSourceRow + noteIds.size();
            sourceGroup = group;
            noteIds.append(noteId);
            continue;
        }
        if (storageId == anchorStorageId && noteId == anchorNoteId)
            insertion = remaining.size() + (insertAfter ? 1 : 0);
        remaining.append(index);
    }
    if (insertion < 0 || noteIds.size() != selected.size()) {
        setError(tr("The notes used for reordering are no longer available"));
        return false;
    }
    if (contiguous && firstSourceRow == insertion) {
        setError({});
        return true;
    }

    const auto newer = insertion > 0 ? remaining.at(insertion - 1) : QModelIndex {};
    const auto older = insertion < remaining.size() ? remaining.at(insertion) : QModelIndex {};
    if ((newer.isValid() && orderGroup(newer) < sourceGroup) || (older.isValid() && orderGroup(older) > sourceGroup)) {
        setError(tr("Notes can only be reordered within their favorite group"));
        return false;
    }
    const auto timeInGroup = [&](const QModelIndex &index) {
        return orderGroup(index) == sourceGroup ? index.data(NotesModel::ModifiedTimeRole).toDateTime() : QDateTime {};
    };

    const auto newerTime = timeInGroup(newer);
    const auto olderTime = timeInGroup(older);
    setError({});
    return operations_->reorderBetween(storage, noteIds, newerTime, olderTime);
}

bool NotesWorkspaceController::moveStorage(const QString &sourceStorageId, const QString &destinationStorageId)
{
    return storagePriorityModel_ && storagePriorityModel_->moveStorageById(sourceStorageId, destinationStorageId);
}

bool NotesWorkspaceController::moveStorageToRow(const QString &sourceStorageId, int destinationRow)
{
    return storagePriorityModel_ && storagePriorityModel_->moveStorageToRow(sourceStorageId, destinationRow);
}

} // namespace AnyKeep
