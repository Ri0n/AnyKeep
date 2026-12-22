#pragma once

#include "note.h"
#include "notemanager.h"
#include "storagejob.h"

#include <QCoreApplication>

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QUuid>
#include <QVariantList>

#include <functional>
#include <memory>
#include <utility>

namespace AnyKeep {

class DraftManager;
class FolderCatalogManager;
class FolderOperationsController;
class NoteEditor;

// Application/profile-scoped orchestration of explicit note operations.
// Never owns a view, model, or workspace. DraftManager owns durable mutation
// and publication; jobs and in-process ordering survive any workspace.
class NoteOperationsController final : public QObject {
    Q_OBJECT
public:
    NoteOperationsController(DraftManager *drafts, FolderCatalogManager *catalog);
    FolderCatalogManager *folderCatalogManager() const { return folderCatalogManager_; }
    bool busy() const;
    bool metadataBatchBusy() const { return metadataBatchBusy_; }
    bool movePreparationBusy() const { return movePreparationBusy_; }
    QString errorString() const { return errorString_; }

    bool moveNote(const QString &sourceStorageId, const QString &noteId, const QString &destinationStorageId);
    bool retargetEditor(NoteEditor *editor, const QString &destinationStorageId);
    bool copyNote(const QString &sourceStorageId, const QString &noteId, const QString &destinationStorageId);
    bool moveNotes(const QVariantList &notes, const QString &destinationStorageId, const QString &anchorNoteId,
                   bool insertAfter);
    using MoveCompletion = std::function<void(const QVariantList &)>;
    using MetadataCompletion = std::function<void(const QVariantList &, const QString &)>;
    bool moveSelectedNotes(const QVariantList &notes, const QString &destinationStorageId, MoveCompletion completion);
    bool reorderBetween(NoteStorage *storage, const QStringList &noteIds, const QDateTime &newer,
                        const QDateTime &older);
    bool addTagToNotes(const QVariantList &notes, const QString &tag, MetadataCompletion completion);
    bool setNotesFavorite(const QVariantList &notes, bool favorite, MetadataCompletion completion);
    bool isRecycledNote(const QString &storageId, const QString &noteId) const;
    QUuid effectiveFolderId(const Note &note) const;

signals:
    void busyChanged();
    void errorStringChanged();
    void metadataBatchBusyChanged();
    void movePreparationBusyChanged();

private:
    struct Strings { Q_DECLARE_TR_FUNCTIONS(AnyKeep::NotesWorkspaceController) };

    struct PendingReorder {
        QPointer<NoteStorage> storage;
        QString afterNoteId;
        QStringList orderedNoteIds;
        qsizetype pendingMoves { 0 };
    };
    using Reorder = std::shared_ptr<PendingReorder>;
    struct PendingMove {
        Reorder reorder;
        int index { -1 };
    };

    void beginOperation();
    void endOperation();
    void setError(const QString &error);
    // Jobs are non-null and can already be finished when returned.
    template<typename Job, typename Completion>
    void observeJob(Job *job, NoteStorage *storage, Completion completion)
    {
        Q_ASSERT(job);
        beginOperation();
        const auto finish = [this, job, completion = std::move(completion)] {
            completion(job);
            job->deleteLater();
            endOperation();
        };
        if (job->isFinished()) {
            finish();
            return;
        }
        Q_ASSERT(storage);
        connect(job, &StorageJob::finished, this, finish);
        connect(NoteManager::instance(), &NoteManager::storageRemoved, job,
                [job, storage](NoteStorage::Ptr removed) {
                    if (removed == storage)
                        job->fail({ StorageError::Unavailable, Strings::tr("The source storage is unavailable"), false });
                });
    }
    QUuid sourceDraftId(const QString &storageId, const QString &noteId) const;
    void trackPendingMove(const QUuid &draftId, const Reorder &reorder, int index);
    void finishPendingMove(const QUuid &draftId, const QString &destinationNoteId);
    void prunePendingMoves();
    bool moveDraftTo(const QUuid &draftId, const QString &destinationStorageId, const Reorder &reorder, int index);
    bool copyDraftTo(const QUuid &draftId, const QString &destinationStorageId);
    bool copySnapshot(const Note &note, const QString &destinationStorageId, bool folderOverride = false);
    bool startNoteMoves(const QVariantList &notes, const QString &destinationStorageId, const QString &anchorNoteId,
                        bool insertAfter, MoveCompletion completion);
    bool moveNoteAt(const QString &sourceStorageId, const QString &noteId, const QString &destinationStorageId,
                    const Reorder &reorder = {}, int index = -1,
                    std::function<void(bool, const QString &)> prepared = {});
    bool startStorageReorder(NoteStorage *storage, const QStringList &noteIds, const QString &afterNoteId);
    void trackReorderJob(NoteReorderJob *job, NoteStorage *storage);
    void completePendingReorderMove(const Reorder &reorder, int index, const QString &destinationNoteId);
    bool updateNotesMetadata(const QVariantList &notes, const QString &tag, int favoriteChange,
                             MetadataCompletion completion);

    DraftManager *draftManager_;
    FolderCatalogManager *folderCatalogManager_;
    FolderOperationsController *folderOperations_;
    QHash<QUuid, PendingMove> pendingMoves_;
    bool metadataBatchBusy_ { false };
    bool movePreparationBusy_ { false };
    int pendingOperations_ { 0 };
    QString errorString_;
};

} // namespace AnyKeep
