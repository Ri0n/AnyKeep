#include "notesworkspacecontroller.h"
#include "operations/controller.h"

namespace AnyKeep {

bool NotesWorkspaceController::addTagToNotes(const QVariantList &notes, const QString &tag)
{
    setError({});
    return operations_->addTagToNotes(notes, tag,
        [workspace = QPointer<NotesWorkspaceController>(this)](const QVariantList &failed, const QString &error) {
            if (workspace)
                emit workspace->metadataBatchFinished(failed, error);
        });
}

bool NotesWorkspaceController::setNotesFavorite(const QVariantList &notes, bool favorite)
{
    setError({});
    return operations_->setNotesFavorite(notes, favorite,
        [workspace = QPointer<NotesWorkspaceController>(this)](const QVariantList &failed, const QString &error) {
            if (workspace)
                emit workspace->metadataBatchFinished(failed, error);
        });
}

} // namespace AnyKeep
