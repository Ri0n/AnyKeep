#include "operations/controller.h"

#include "draftmanager.h"
#include "noteeditor.h"
#include "notemanager.h"
#include "notestorage.h"
#include "notetagline.h"
#include "storagejob.h"

#include <QSet>
#include <memory>
#include <utility>

namespace AnyKeep {

bool NoteOperationsController::addTagToNotes(const QVariantList &notes, const QString &tag,
                                             MetadataCompletion completion)
{
    const QString trimmed = tag.trimmed();
    const QString name = trimmed.startsWith(QLatin1Char('#')) ? trimmed.mid(1) : trimmed;
    if (!NoteTagLine::isValidTagName(name)) {
        setError(Strings::tr("Invalid tag name"));
        return false;
    }
    return updateNotesMetadata(notes, name, -1, std::move(completion));
}

bool NoteOperationsController::setNotesFavorite(const QVariantList &notes, bool favorite,
                                                MetadataCompletion completion)
{
    return updateNotesMetadata(notes, {}, favorite ? 1 : 0, std::move(completion));
}

bool NoteOperationsController::updateNotesMetadata(const QVariantList &notes, const QString &tag, int favoriteChange,
                                                   MetadataCompletion completion)
{
    if (metadataBatchBusy_) {
        setError(Strings::tr("Another bulk note operation is still running"));
        return false;
    }
    if (notes.isEmpty()) {
        setError(Strings::tr("Select notes first"));
        return false;
    }

    struct BatchState {
        int remaining { 0 };
        QVariantList failed;
        QStringList errors;
    };
    auto batch = std::make_shared<BatchState>();
    batch->remaining = notes.size();
    metadataBatchBusy_ = true;
    emit metadataBatchBusyChanged();

    const auto complete = [this, batch, completion = std::move(completion)](const QVariantMap &descriptor, const QString &error) {
        if (!error.isEmpty()) {
            batch->failed.append(descriptor);
            const QString title = descriptor.value(QStringLiteral("title")).toString();
            batch->errors.append(title.isEmpty() ? error : title + QStringLiteral(": ") + error);
        }
        if (--batch->remaining > 0)
            return;
        metadataBatchBusy_ = false;
        emit metadataBatchBusyChanged();
        const QString summary = batch->errors.isEmpty() ? QString()
            : Strings::tr("%n selected note(s) could not be updated", nullptr, int(batch->failed.size()))
                  + QStringLiteral(": ") + batch->errors.join(QStringLiteral("; "));
        setError(summary);
        if (completion)
            completion(batch->failed, summary);
    };

    const auto applyToEditor = [tag, favoriteChange](NoteEditor *editor) -> QString {
        Q_ASSERT(editor);
        if (favoriteChange >= 0) {
            if (!editor->supportsFavorite())
                return QObject::tr("Favorites are not supported by this storage");
            editor->setFavorite(bool(favoriteChange));
        }
        if (!tag.isEmpty() && !editor->addTag(tag))
            return editor->errorString().isEmpty() ? QObject::tr("Could not add tag") : editor->errorString();
        if (!editor->save())
            return editor->errorString().isEmpty() ? QObject::tr("Could not save note draft") : editor->errorString();
        return {};
    };

    const auto applyDraft = [this, tag, favoriteChange, applyToEditor](const QUuid &draftId) {
        if (auto *editor = draftManager_->liveEditorForDraft(draftId))
            return applyToEditor(editor);
        return draftManager_->updatePendingMetadata(draftId, tag, favoriteChange).message;
    };

    QSet<QString> seen;
    for (const QVariant &value : notes) {
        const QVariantMap descriptor = value.toMap();
        const QString storageId = descriptor.value(QStringLiteral("storageId")).toString();
        const QString noteId = descriptor.value(QStringLiteral("noteId")).toString();
        const QString key = storageId + QChar(0x1f) + noteId;
        if (storageId.isEmpty() || noteId.isEmpty() || seen.contains(key)) {
            complete(descriptor, Strings::tr("Invalid or duplicate note selection"));
            continue;
        }
        seen.insert(key);
        if (isRecycledNote(storageId, noteId)) {
            complete(descriptor, Strings::tr("Restore this note before changing its metadata"));
            continue;
        }

        const bool isDraft = storageId == DraftManager::draftsStorageId();
        auto storage = isDraft ? NoteStorage::Ptr {} : NoteManager::instance()->storage(storageId);
        if (!isDraft && !storage) {
            complete(descriptor, Strings::tr("The note storage is unavailable"));
            continue;
        }
        if (!isDraft && !storage->canAcceptWrites()) {
            complete(descriptor, Strings::tr("The note storage is read-only"));
            continue;
        }
        if (favoriteChange >= 0 && (isDraft || !storage->supportsFavorite())) {
            complete(descriptor, Strings::tr("Favorites are not supported by this storage"));
            continue;
        }

        if (const auto draftId = sourceDraftId(storageId, noteId); !draftId.isNull()) {
            complete(descriptor, applyDraft(draftId));
            continue;
        }
        if (isDraft) {
            complete(descriptor, Strings::tr("The selected draft no longer exists"));
            continue;
        }

        observeJob(storage->loadNoteAsync(noteId, this), storage,
                   [this, descriptor, storageId, noteId, applyDraft, applyToEditor, complete](NoteLoadJob *job) {
            if (job->state() != StorageJob::Succeeded) {
                complete(descriptor, job->error().message.isEmpty() ? Strings::tr("Could not load note")
                                                                   : job->error().message);
                return;
            }
            // Prefer a canonical editor/draft opened during the provider load.
            if (const auto draftId = sourceDraftId(storageId, noteId); !draftId.isNull()) {
                complete(descriptor, applyDraft(draftId));
                return;
            }
            NoteEditor editor(job->result(), *draftManager_);
            auto error = applyToEditor(&editor);
            if (error.isEmpty() && !editor.close())
                error = editor.errorString().isEmpty() ? QObject::tr("Could not queue note publication")
                                                       : editor.errorString();
            complete(descriptor, error);
        });
    }
    return true;
}

} // namespace AnyKeep
