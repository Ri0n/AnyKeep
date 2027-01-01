#include "draftmanager.h"
#include "filedraftstore.h"
#include "filefoldercatalogstore.h"
#include "foldercatalogmanager.h"
#include "foldernotesmodel.h"
#include "folderoperationscontroller.h"
#include "noteblockmodel.h"
#include "notedata.h"
#include "noteeditor.h"
#include "notemanager.h"
#include "notesindex.h"
#include "notesmodel.h"
#include "notessearchmodel.h"
#include "notesworkspacecontroller.h"
#include "notetransfercontroller.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include "secureenvelope.h"

#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using namespace AnyKeep;

class WorkspaceFolderStorage final : public NoteStorage {
    Q_OBJECT
public:
    explicit WorkspaceFolderStorage(QString id, QObject *parent = nullptr) : NoteStorage(parent), id_(std::move(id)) {}

    bool                init() override { return true; }
    const QString       systemName() const override { return id_; }
    const QString       name() const override { return id_; }
    QIcon               storageIcon() const override { return {}; }
    QIcon               noteIcon() const override { return {}; }
    bool                isAccessible() const override { return true; }
    bool                canAcceptWrites() const override { return writeAvailable; }
    QList<Note::Format> availableFormats() const override { return formats; }
    QList<Note>         noteList(int limit = 0) override { return limit > 0 ? notes.mid(0, limit) : notes; }
    Note                note(const QString &id) override
    {
        for (const auto &candidate : notes) {
            if (candidate.id() == id)
                return candidate;
        }
        return {};
    }
    NoteLoadJob *loadNoteAsync(const QString &id, QObject *owner = nullptr) override
    {
        if (id != deferredLoadId)
            return NoteStorage::loadNoteAsync(id, owner);
        auto *job = new NoteLoadJob(owner ? owner : this);
        job->start();
        deferredLoad = job;
        return job;
    }
    NoteSaveJob *saveNoteAsync(const Note &note, QObject *owner = nullptr) override
    {
        if (!deferSaves)
            return NoteStorage::saveNoteAsync(note, owner);
        auto *job = new NoteSaveJob(owner ? owner : this);
        job->start();
        lastRequestedFormat = note.format();
        deferredSave = job;
        return job;
    }
    Note createNote() override
    {
        Note note(new NoteData(this));
        note.setLastChangeUTC(QDateTime::currentDateTimeUtc());
        return note;
    }
    bool saveNote(const Note &note) override
    {
        ++saveCalls;
        lastSavedFolderId = note.folderId();
        return true;
    }
    bool                 supportsNativeFolders() const override { return snapshotFolderWrites; }
    bool                 supportsDraftSnapshotSave() const override { return snapshotFolderWrites; }
    NoteFolderChangeJob *changeNoteFolderAsync(const Note &note, QObject *owner = nullptr) override
    {
        ++folderChangeCalls;
        return NoteStorage::changeNoteFolderAsync(note, owner);
    }
    void removeNote(const QString &) override { ++removeCalls; }
    int removeCalls { 0 };
    bool supportsNoteReordering() const override { return allowReorder; }
    NoteReorderJob *reorderNotesAsync(const QStringList &ids, const QString &after, QObject *owner) override
    {
        if (!allowReorder)
            return NoteStorage::reorderNotesAsync(ids, after, owner);
        reorderedNotes = ids;
        ++reorderCalls;
        auto *job = new NoteReorderJob(owner ? owner : this);
        job->start();
        job->complete();
        return job;
    }

    bool allowReorder { false };
    QStringList reorderedNotes;
    int reorderCalls { 0 };

    QList<Note::Format>   formats { Note::Markdown };
    Note::Format          lastRequestedFormat { Note::PlainText };
    bool                  snapshotFolderWrites { false };
    bool                  writeAvailable { true };
    bool                  deferSaves { false };
    QString               deferredLoadId;
    QPointer<NoteLoadJob> deferredLoad;
    QPointer<NoteSaveJob> deferredSave;
    int                   saveCalls { 0 };
    int                   folderChangeCalls { 0 };
    QUuid                 lastSavedFolderId;

    Note makeNote(const QString &id, const QString &title)
    {
        Note note(new NoteData(this));
        note.setId(id);
        note.setTitle(title);
        note.setText({}, Note::Markdown);
        note.setLastChangeUTC(QDateTime::currentDateTimeUtc());
        return note;
    }

    QList<Note> notes;

private:
    QString id_;
};

class NotesWorkspaceFoldersTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void copiesAndFollowsNoteLinks();
    void createsUnnamedFoldersForInlineRename();
    void createsFoldersWithInitialFlagsAtomically();
    void exposesFoldersAndMovesCleanEditorMetadata();
    void recycleBinHidesNotesUntilRestored();
    void draftAndRecycleChangesKeepAnUnrelatedEditorAndRows();
    void recyclesLiveSnapshotWithOneStorageWriter_data();
    void recyclesLiveSnapshotWithOneStorageWriter();
    void pendingRecycledSnapshotAppearsInRecycleBinNotDrafts();
    void deletesFolderBranchesWithSessionUndo();
    void recentReorderRejectsSelectionFromMultipleStorages();
    void exposesBodySearchMatchesForEditorFind();
    void sharesLiveModelAcrossViewsAndRetargetsMove();
    void bulkMoveReportsDurableDraftsWithPartialSourceFailure_data();
    void bulkMoveReportsDurableDraftsWithPartialSourceFailure();
    void opensDurableDraftWithoutTargetStorage();
    void backgroundTransferSurvivesWorkspaceAndRetry_data();
    void backgroundTransferSurvivesWorkspaceAndRetry();
};

void NotesWorkspaceFoldersTest::initTestCase()
{
    QVERIFY2(FileFolderCatalogStore::cryptoAvailable(), "AES-256-GCM unavailable");
}

static std::unique_ptr<FileFolderCatalogStore> makeCatalogStore(QTemporaryDir &directory)
{
    return std::make_unique<FileFolderCatalogStore>(directory.filePath(QStringLiteral("folders.bin")),
                                                    SecureEnvelope::generateMasterKey());
}

static std::unique_ptr<FileDraftStore> makeDraftStore(QTemporaryDir &directory)
{
    return std::make_unique<FileDraftStore>(directory.filePath(QStringLiteral("drafts")),
                                            SecureEnvelope::generateMasterKey());
}

void NotesWorkspaceFoldersTest::copiesAndFollowsNoteLinks()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());
    auto storage = std::make_unique<WorkspaceFolderStorage>(QStringLiteral("reference-test"));
    auto *raw = storage.get();
    const auto start = raw->makeNote(QStringLiteral("start"), QStringLiteral("Start"));
    const auto target = raw->makeNote(QStringLiteral("id & #42%20(1)"), QStringLiteral("План [2027]"));
    raw->notes = { start, target };
    auto *manager = NoteManager::instance();
    manager->registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([manager, raw] { manager->unregisterStorage(raw); });
    QTRY_COMPARE(manager->notesIndex()->noteCount(raw->systemName()), 2);
    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    QVERIFY(workspace.openNote(raw->systemName(), start.id()));
    QTRY_VERIFY(workspace.editor());
    QVERIFY(workspace.copyNoteLink(raw->systemName(), target.id()));
    auto *mime = QGuiApplication::clipboard()->mimeData();
    QVERIFY(mime && mime->hasText());
    const auto href = mime->text();
    QVERIFY(href.startsWith(QStringLiteral("anykeep://note?")));
    QVERIFY(!href.contains(QLatin1Char(' ')));
    const auto link = workspace.editor()->resolveNoteLink(href);
    QCOMPARE(link.value("storageId").toString(), raw->systemName());
    QCOMPARE(link.value("noteId").toString(), target.id());
    const auto imported = NoteTransferController().importMimeData(mime);
    QVERIFY(imported);
    QCOMPARE(imported.sourceMimeType, QStringLiteral("text/markdown"));
    QCOMPARE(imported.fragment.blocks.size(), 1);
    QVERIFY(imported.fragment.blocks.first().markdown.contains(href));
    QMimeData plain;
    plain.setText(href);
    const auto fallback = NoteTransferController().importMimeData(&plain);
    QVERIFY(fallback);
    QCOMPARE(fallback.fragment.blocks.size(), 1);
    QCOMPARE(fallback.fragment.blocks.first().markdown, imported.fragment.blocks.first().markdown);
    for (const auto &invalid : { href + QStringLiteral("&id=other"),
                                 QStringLiteral("anykeep://note?storage=missing&id=start"),
                                 QStringLiteral("anykeep://note?storage=reference-test&id=..%2Foutside"),
                                 QStringLiteral("anykeep://other?storage=reference-test&id=start") })
        QVERIFY(workspace.editor()->resolveNoteLink(invalid).isEmpty());
    QVERIFY(workspace.openLinkedNote(raw->systemName(), start.id()));
    QVERIFY(!workspace.hasPreviousNote());
    raw->deferredLoadId = target.id();
    QVERIFY(workspace.openLinkedNote(raw->systemName(), target.id()));
    QVERIFY(workspace.loading());
    workspace.cancelPendingOpen();
    QVERIFY(!workspace.loading());
    QCOMPARE(workspace.currentNoteId(), start.id());
    QVERIFY(!workspace.hasPreviousNote());
    raw->deferredLoadId.clear();
    QVERIFY(workspace.openLinkedNote(raw->systemName(), target.id()));
    QTRY_COMPARE(workspace.currentNoteId(), target.id());
    QVERIFY(workspace.hasPreviousNote());
    workspace.returnToPreviousNote();
    QTRY_COMPARE(workspace.currentNoteId(), start.id());
    QVERIFY(!workspace.hasPreviousNote());
    QVERIFY(workspace.closeCurrentNote());
}

void NotesWorkspaceFoldersTest::createsUnnamedFoldersForInlineRename()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager     catalog(makeCatalogStore(directory));
    DraftManager             drafts(makeDraftStore(directory));
    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    QVERIFY(catalog.initialize());

    const auto first  = workspace.createFolder({});
    const auto second = workspace.createFolder({});
    QVERIFY(!first.isEmpty());
    QVERIFY(!second.isEmpty());
    QCOMPARE(catalog.catalog().folder(QUuid(first))->name, QStringLiteral("New folder"));
    QCOMPARE(catalog.catalog().folder(QUuid(second))->name, QStringLiteral("New folder 2"));
}

void NotesWorkspaceFoldersTest::createsFoldersWithInitialFlagsAtomically()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager     catalog(makeCatalogStore(directory));
    DraftManager             drafts(makeDraftStore(directory));
    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    QVERIFY(catalog.initialize());

    QSignalSpy changed(&catalog, &FolderCatalogManager::catalogChanged);
    const auto rootId = workspace.createFolderWithFlags(QStringLiteral("Important"), {}, true, false);
    QVERIFY(!rootId.isEmpty());
    const auto *root = catalog.catalog().folder(QUuid(rootId));
    QVERIFY(root);
    QCOMPARE(root->name, QStringLiteral("Important"));
    QVERIFY(root->favorite);
    QVERIFY(!root->archived);
    QCOMPARE(changed.count(), 1);

    const auto archivedId = workspace.createFolderWithFlags(QStringLiteral("Old notes"), rootId, false, true);
    QVERIFY(!archivedId.isEmpty());
    const auto *child = catalog.catalog().folder(QUuid(archivedId));
    QVERIFY(child);
    QCOMPARE(child->parentId, QUuid(rootId));
    QCOMPARE(child->name, QStringLiteral("Old notes"));
    QVERIFY(!child->favorite);
    QVERIFY(child->archived);
    QCOMPARE(changed.count(), 2);

    // Existing desktop clients still get an unnamed, unflagged folder for
    // their inline-rename flow.
    const auto desktopId = workspace.createFolder({});
    QVERIFY(!desktopId.isEmpty());
    const auto *desktop = catalog.catalog().folder(QUuid(desktopId));
    QVERIFY(desktop);
    QVERIFY(!desktop->favorite);
    QVERIFY(!desktop->archived);
    QCOMPARE(changed.count(), 3);
}

void NotesWorkspaceFoldersTest::exposesFoldersAndMovesCleanEditorMetadata()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());

    auto storage   = std::make_unique<WorkspaceFolderStorage>(QStringLiteral("workspace-folders"));
    storage->notes = { storage->makeNote(QStringLiteral("note"), QStringLiteral("Workspace note")) };
    auto *raw      = storage.get();
    auto *manager  = NoteManager::instance();
    manager->registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([manager, raw]() {
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });
    QTRY_VERIFY(manager->notesIndex()->hasSnapshot(raw->systemName()));

    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    const auto               projects = workspace.createFolder(QStringLiteral("Projects"));
    QVERIFY(!projects.isEmpty());
    const auto child = workspace.createFolder(QStringLiteral("AnyKeep"), projects);
    QVERIFY(!child.isEmpty());
    const auto archive = workspace.createFolder(QStringLiteral("Archive"));
    QVERIFY(!archive.isEmpty());
    QVERIFY(workspace.moveFolderBefore(archive, {}, projects));
    const auto rootFolders = catalog.catalog().children();
    QCOMPARE(rootFolders.size(), 2);
    QCOMPARE(rootFolders.first().id, QUuid(archive));
    QCOMPARE(rootFolders.last().id, QUuid(projects));
    QCOMPARE(workspace.folderNotesModel()->rowCount(), 5);
    QCOMPARE(workspace.folderNotesModel()->index(0, 0).data(FolderNotesModel::TitleRole).toString(),
             QStringLiteral("Archive"));

    QVERIFY(workspace.openNote(raw->systemName(), QStringLiteral("note")));
    QTRY_VERIFY(workspace.currentEditor());
    QVERIFY(workspace.assignCurrentNoteFolder(child));
    QCOMPARE(workspace.currentFolderId(), child);
    QCOMPARE(workspace.folderIdForNote(raw->systemName(), QStringLiteral("note")), child);
    QVERIFY(!workspace.editor()->isDirty());
    QCOMPARE(catalog.catalog().folderForNote(raw->systemName(), QStringLiteral("note")), QUuid(child));

    // Drag boundaries can transiently serialize an empty folder as a null
    // UUID. It must retain the same "Unsorted" meaning for the active editor.
    QVERIFY(workspace.assignNoteFolder(raw->systemName(), QStringLiteral("note"),
                                       QStringLiteral("00000000-0000-0000-0000-000000000000")));
    QCOMPARE(workspace.currentFolderId(), QString());
    QCOMPARE(catalog.catalog().folderForNote(raw->systemName(), QStringLiteral("note")), QUuid {});

    QVERIFY(workspace.collapseAllFolders());
    QVERIFY(catalog.catalog().folder(QUuid(projects))->collapsed);
    QVERIFY(catalog.catalog().folder(QUuid(child))->collapsed);

    QVERIFY(workspace.setUnsortedCollapsed(true));
    const auto unsortedRow = workspace.folderNotesModel()->rowCount() - 1;
    QCOMPARE(workspace.folderNotesModel()->index(unsortedRow, 0).data(FolderNotesModel::RowKindRole).toInt(),
             int(FolderNotesModel::UnsortedRow));
    QVERIFY(workspace.folderNotesModel()->index(unsortedRow, 0).data(FolderNotesModel::CollapsedRole).toBool());
}

void NotesWorkspaceFoldersTest::draftAndRecycleChangesKeepAnUnrelatedEditorAndRows()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());

    auto  storage = std::make_unique<WorkspaceFolderStorage>(QStringLiteral("incremental-workspace-notes"));
    auto *raw     = storage.get();
    auto  editing = raw->makeNote(QStringLiteral("editing"), QStringLiteral("Editing"));
    editing.setText(QStringLiteral("Active document"), Note::Markdown);
    auto other = raw->makeNote(QStringLiteral("other"), QStringLiteral("Other"));
    other.setLastChangeUTC(editing.lastChangeUTC().addSecs(-60));
    raw->notes    = { editing, other };
    auto *manager = NoteManager::instance();
    manager->registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([manager, raw] { manager->unregisterStorage(raw); });
    QTRY_COMPARE(manager->notesIndex()->noteCount(raw->systemName()), 2);

    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    QVERIFY(workspace.openNote(raw->systemName(), editing.id()));
    QTRY_VERIFY(workspace.editor());
    const QPointer<NoteEditor>  editor(workspace.editor());
    auto                       *document = editor->model();
    const auto                  contents = document->contents();
    auto                       *grouped  = workspace.sourceModel();
    auto                       *recent   = workspace.recentNotesModel();
    const auto                  parent   = grouped->index(0, 0);
    const QPersistentModelIndex groupedEditing(grouped->index(0, 0, parent));
    const QPersistentModelIndex groupedOther(grouped->index(1, 0, parent));
    const QPersistentModelIndex recentEditing(recent->index(0, 0));
    const QPersistentModelIndex recentOther(recent->index(1, 0));
    QCOMPARE(groupedEditing.data(NotesModel::NoteIdRole).toString(), editing.id());
    QCOMPARE(recentEditing.data(NotesModel::NoteIdRole).toString(), editing.id());
    QSignalSpy groupedReset(grouped, &QAbstractItemModel::modelReset);
    QSignalSpy recentReset(recent, &QAbstractItemModel::modelReset);
    QSignalSpy groupedRemoved(grouped, &QAbstractItemModel::rowsRemoved);
    QSignalSpy recentRemoved(recent, &QAbstractItemModel::rowsRemoved);
    QSignalSpy groupedInserted(grouped, &QAbstractItemModel::rowsInserted);
    QSignalSpy recentInserted(recent, &QAbstractItemModel::rowsInserted);

    const auto draft = drafts.acquireEditingSession(other);
    QVERIFY(!drafts.saveEditing(draft, other, QStringLiteral("Pending title"), QStringLiteral("Pending body"),
                                Note::Markdown));
    QCOMPARE(groupedOther.row(), 0);
    QCOMPARE(recentOther.row(), 0);
    QCOMPARE(groupedOther.data(NotesModel::TitleRole).toString(), QStringLiteral("Pending title"));
    QVERIFY(recentOther.data(NotesModel::PendingDraftRole).toBool());
    QVERIFY(!drafts.saveEditing(draft, other, QStringLiteral("Updated title"), QStringLiteral("Updated body"),
                                Note::Markdown));
    QCOMPARE(recentOther.data(NotesModel::TitleRole).toString(), QStringLiteral("Updated title"));
    QVERIFY(!drafts.discard(draft));
    drafts.releaseEditingSession(draft);
    QCOMPARE(groupedEditing.row(), 0);
    QCOMPARE(recentEditing.row(), 0);
    QCOMPARE(groupedRemoved.size(), 0);
    QCOMPARE(recentRemoved.size(), 0);
    QCOMPARE(groupedInserted.size(), 0);
    QCOMPARE(recentInserted.size(), 0);

    QVERIFY(workspace.trashNote(raw->systemName(), other.id()));
    QCOMPARE(groupedRemoved.size(), 1);
    QCOMPARE(recentRemoved.size(), 1);
    QVERIFY(!groupedOther.isValid());
    QVERIFY(!recentOther.isValid());
    QVERIFY(workspace.undoTrash());
    QCOMPARE(groupedInserted.size(), 1);
    QCOMPARE(recentInserted.size(), 1);
    QCOMPARE(groupedEditing.row(), 0);
    QCOMPARE(recentEditing.row(), 0);
    QVERIFY(editor);
    QCOMPARE(workspace.editor(), editor.data());
    QCOMPARE(editor->model(), document);
    QCOMPARE(document->contents(), contents);
    QCOMPARE(groupedReset.size(), 0);
    QCOMPARE(recentReset.size(), 0);
}

void NotesWorkspaceFoldersTest::recycleBinHidesNotesUntilRestored()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());

    auto storage   = std::make_unique<WorkspaceFolderStorage>(QStringLiteral("workspace-recycle"));
    storage->notes = { storage->makeNote(QStringLiteral("note"), QStringLiteral("Recyclable note")) };
    auto *raw      = storage.get();
    auto *manager  = NoteManager::instance();
    manager->registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([manager, raw] {
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });
    QTRY_VERIFY(manager->notesIndex()->hasSnapshot(raw->systemName()));

    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    QTRY_COMPARE(workspace.sourceModel()->rowCount(workspace.sourceModel()->index(0, 0)), 1);
    QTRY_COMPARE(workspace.recentNotesModel()->rowCount(), 1);
    QVERIFY(workspace.trashNote(raw->systemName(), QStringLiteral("note")));
    QVERIFY(workspace.canUndoTrash());
    QCOMPARE(workspace.lastTrashedItemName(), QStringLiteral("Recyclable note"));
    QVERIFY(catalog.catalog().isRecycled(raw->systemName(), QStringLiteral("note")));
    QTRY_COMPARE(workspace.sourceModel()->rowCount(workspace.sourceModel()->index(0, 0)), 0);
    QTRY_COMPARE(workspace.recentNotesModel()->rowCount(), 0);
    QVERIFY(workspace.undoTrash());
    QVERIFY(!workspace.canUndoTrash());
    QVERIFY(!catalog.catalog().isRecycled(raw->systemName(), QStringLiteral("note")));
    QTRY_COMPARE(workspace.sourceModel()->rowCount(workspace.sourceModel()->index(0, 0)), 1);
    QTRY_COMPARE(workspace.recentNotesModel()->rowCount(), 1);

    // A live editor creates a pending draft overlay. Recycling it must
    // still hide the note from Recent, even before publication completes.
    QVERIFY(workspace.openNote(raw->systemName(), QStringLiteral("note")));
    QTRY_VERIFY(workspace.editor() != nullptr);
    QVERIFY(workspace.trashNote(raw->systemName(), QStringLiteral("note")));
    QVERIFY(workspace.canUndoTrash());
    QTRY_COMPARE(workspace.recentNotesModel()->rowCount(), 0);
    QVERIFY(workspace.restoreRecycledNote(raw->systemName(), QStringLiteral("note")));
    QVERIFY(!workspace.canUndoTrash());
}

void NotesWorkspaceFoldersTest::recyclesLiveSnapshotWithOneStorageWriter_data()
{
    QTest::addColumn<bool>("standalone");
    QTest::newRow("workspace") << false;
    QTest::newRow("standalone-publication") << true;
}

void NotesWorkspaceFoldersTest::recyclesLiveSnapshotWithOneStorageWriter()
{
    QFETCH(bool, standalone);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());

    auto storage = std::make_unique<WorkspaceFolderStorage>(QStringLiteral("workspace-snapshot-recycle"));
    storage->snapshotFolderWrites = true;
    storage->notes = { storage->makeNote(QStringLiteral("note"), QStringLiteral("Note with remote snapshot")) };
    auto *raw      = storage.get();
    auto *manager  = NoteManager::instance();
    manager->registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([manager, raw]() {
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });
    QTRY_VERIFY(manager->notesIndex()->hasSnapshot(raw->systemName()));

    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    QVERIFY(workspace.openNote(raw->systemName(), QStringLiteral("note")));
    QTRY_VERIFY(workspace.editor() != nullptr);
    workspace.editor()->setText(QStringLiteral("Edited before recycling"));
    if (standalone) {
        // Exercise the same prepared recycle path as NoteDialog, without
        // constructing a second workspace or using the singleton catalog.
        const auto prepared = drafts.prepareForRecycle(raw->systemName(), QStringLiteral("note"),
                                                        FolderCatalog::recycleBinId(), workspace.editor()->draftId());
        QVERIFY(prepared);
        QVERIFY(!prepared.value.draftId.isNull());
        QVERIFY(!catalog.recycleNote(prepared.value.storageId, prepared.value.noteId, {}));
        FolderOperationsController operations(&catalog, manager);
        QVERIFY(operations.publishRecycledNote(drafts, prepared.value.storageId, prepared.value.noteId,
                                               prepared.value.draftId));
    } else {
        QVERIFY(workspace.trashNote(raw->systemName(), QStringLiteral("note")));
    }

    QVERIFY(catalog.catalog().isRecycled(raw->systemName(), QStringLiteral("note")));
    QTRY_COMPARE(workspace.recentNotesModel()->rowCount(), 0);
    // The durable snapshot already publishes the folder. A parallel native
    // folder update would race it and could overwrite the remote recycle path.
    QCOMPARE(raw->folderChangeCalls, 0);
    QTRY_VERIFY(raw->saveCalls > 0);
    QCOMPARE(raw->lastSavedFolderId, FolderCatalog::recycleBinId());
}

void NotesWorkspaceFoldersTest::pendingRecycledSnapshotAppearsInRecycleBinNotDrafts()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());

    auto storage = std::make_unique<WorkspaceFolderStorage>(QStringLiteral("workspace-offline-recycle"));
    storage->snapshotFolderWrites = true;
    storage->notes                = { storage->makeNote(QStringLiteral("note"), QStringLiteral("Offline note")) };
    auto *raw                     = storage.get();
    auto *manager                 = NoteManager::instance();
    manager->registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([manager, raw]() {
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });
    QTRY_VERIFY(manager->notesIndex()->hasSnapshot(raw->systemName()));

    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    QVERIFY(workspace.openNote(raw->systemName(), QStringLiteral("note")));
    QTRY_VERIFY(workspace.editor() != nullptr);
    workspace.editor()->setText(QStringLiteral("Not yet published"));

    // Simulate Android losing its XMPP connection after editing, but before
    // the explicit recycle transaction can be committed remotely.
    raw->writeAvailable = false;
    QVERIFY(workspace.trashNote(raw->systemName(), QStringLiteral("note")));

    const auto pending = drafts.pendingDraftForNote(raw->systemName(), QStringLiteral("note"));
    QVERIFY(pending);
    QCOMPARE(pending.value.folderId, FolderCatalog::recycleBinId());
    // A successful local recycle must never leave an orphaned Editing record
    // after the last Android editor view has been detached.
    QVERIFY(pending.value.state == DraftRecord::Ready || pending.value.state == DraftRecord::Retry
            || pending.value.state == DraftRecord::Publishing);
    QCOMPARE(drafts.editingSessionCount(pending.value.id), 0);
    QCOMPARE(workspace.recentNotesModel()->rowCount(), 0);
    QCOMPARE(raw->folderChangeCalls, 0);
    QCOMPARE(raw->saveCalls, 0);

    auto *model = qobject_cast<FolderNotesModel *>(workspace.folderNotesModel());
    QVERIFY(model);
    QTRY_VERIFY(model->rowForFolder(FolderCatalog::recycleBinId().toString(QUuid::WithoutBraces)) >= 0);
    const int binRow = model->rowForFolder(FolderCatalog::recycleBinId().toString(QUuid::WithoutBraces));
    QCOMPARE(model->index(binRow, 0).data(FolderNotesModel::NoteCountRole).toInt(), 1);
    const auto recycledRow = model->index(binRow + 1, 0);
    QCOMPARE(recycledRow.data(FolderNotesModel::RowKindRole).toInt(), int(FolderNotesModel::NoteRow));
    QCOMPARE(recycledRow.data(FolderNotesModel::NoteIdRole).toString(), QStringLiteral("note"));
    QCOMPARE(recycledRow.data(FolderNotesModel::PendingDraftRole).toBool(), true);
    QCOMPARE(recycledRow.data(FolderNotesModel::FolderIdRole).toString(),
             FolderCatalog::recycleBinId().toString(QUuid::WithoutBraces));

    for (int row = 0; row < model->rowCount(); ++row)
        QVERIFY(model->index(row, 0).data(FolderNotesModel::RowKindRole).toInt() != int(FolderNotesModel::DraftsRow));

    // A pending recycle does not belong to the ordinary storage view either.
    const auto storageIndex = workspace.sourceModel()->index(0, 0);
    QCOMPARE(workspace.sourceModel()->rowCount(storageIndex), 0);
}

void NotesWorkspaceFoldersTest::deletesFolderBranchesWithSessionUndo()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());

    auto storage   = std::make_unique<WorkspaceFolderStorage>(QStringLiteral("workspace-folder-delete"));
    storage->notes = {
        storage->makeNote(QStringLiteral("one"), QStringLiteral("Parent note")),
        storage->makeNote(QStringLiteral("two"), QStringLiteral("Child note")),
    };
    auto *raw     = storage.get();
    auto *manager = NoteManager::instance();
    manager->registerStorage(std::move(storage));
    const auto cleanup = qScopeGuard([manager, raw] {
        if (manager->storage(raw->systemName()) == raw)
            manager->unregisterStorage(raw);
    });
    QTRY_VERIFY(manager->notesIndex()->hasSnapshot(raw->systemName()));

    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    const auto               parent = workspace.createFolder(QStringLiteral("Projects"));
    const auto               child  = workspace.createFolder(QStringLiteral("AnyKeep"), parent);
    QVERIFY(!parent.isEmpty());
    QVERIFY(!child.isEmpty());
    QVERIFY(workspace.assignNoteFolder(raw->systemName(), QStringLiteral("one"), parent));
    QVERIFY(workspace.assignNoteFolder(raw->systemName(), QStringLiteral("two"), child));

    QVERIFY(workspace.trashNote(raw->systemName(), QStringLiteral("one")));
    QCOMPARE(workspace.lastTrashedItemName(), QStringLiteral("Parent note"));
    QVERIFY(workspace.trashFolder(parent));
    QVERIFY(workspace.canUndoTrash());
    QCOMPARE(workspace.lastTrashedItemName(), QStringLiteral("Projects"));
    QVERIFY(workspace.canUndoFolderTrash());
    QCOMPARE(workspace.lastTrashedFolderName(), QStringLiteral("Projects"));
    QVERIFY(!catalog.catalog().folder(QUuid(parent)));
    QVERIFY(!catalog.catalog().folder(QUuid(child)));
    QVERIFY(catalog.catalog().isRecycled(raw->systemName(), QStringLiteral("one")));
    QVERIFY(catalog.catalog().isRecycled(raw->systemName(), QStringLiteral("two")));

    QVERIFY(workspace.undoTrash());
    QVERIFY(workspace.canUndoTrash());
    QVERIFY(!workspace.canUndoFolderTrash());
    QVERIFY(catalog.catalog().folder(QUuid(parent)));
    QVERIFY(catalog.catalog().folder(QUuid(child)));
    QVERIFY(catalog.catalog().isRecycled(raw->systemName(), QStringLiteral("one")));
    QCOMPARE(catalog.catalog().folderForNote(raw->systemName(), QStringLiteral("two")), QUuid(child));

    QVERIFY(workspace.undoTrash());
    QVERIFY(!workspace.canUndoTrash());
    QCOMPARE(catalog.catalog().folderForNote(raw->systemName(), QStringLiteral("one")), QUuid(parent));
}

void NotesWorkspaceFoldersTest::exposesBodySearchMatchesForEditorFind()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());
    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);

    workspace.setSearchText(QStringLiteral("needle"));
    workspace.setSearchInBody(true);
    QVERIFY(!workspace.noteMatchesBodySearch(QStringLiteral("storage"), QStringLiteral("note")));
    QVERIFY(QMetaObject::invokeMethod(workspace.searchModel(), "noteFound", Qt::DirectConnection,
                                      Q_ARG(QString, QStringLiteral("storage")),
                                      Q_ARG(QString, QStringLiteral("note"))));
    QVERIFY(workspace.noteMatchesBodySearch(QStringLiteral("storage"), QStringLiteral("note")));
    workspace.setSearchInBody(false);
    QVERIFY(!workspace.noteMatchesBodySearch(QStringLiteral("storage"), QStringLiteral("note")));
}

void NotesWorkspaceFoldersTest::recentReorderRejectsSelectionFromMultipleStorages()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());
    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);

    const QVariantList notes {
        QVariantMap { { QStringLiteral("storageId"), QStringLiteral("local") },
                      { QStringLiteral("noteId"), QStringLiteral("one") } },
        QVariantMap { { QStringLiteral("storageId"), QStringLiteral("remote") },
                      { QStringLiteral("noteId"), QStringLiteral("two") } },
    };
    QVERIFY(!workspace.reorderRecentNotes(notes, QStringLiteral("local"), QStringLiteral("anchor"), false));
    QCOMPARE(workspace.errorString(), QStringLiteral("Select notes from one storage to reorder them together"));
}

void NotesWorkspaceFoldersTest::sharesLiveModelAcrossViewsAndRetargetsMove()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());

    auto       source   = std::make_unique<WorkspaceFolderStorage>(QStringLiteral("workspace-live-editor"));
    const auto note     = source->makeNote(QStringLiteral("note"), QStringLiteral("Shared note"));
    const auto removed  = source->makeNote(QStringLiteral("removed"), QStringLiteral("Delete me"));
    const auto recycled = source->makeNote(QStringLiteral("recycled"), QStringLiteral("Recycle me"));
    source->notes       = { note, removed, recycled };
    auto *sourceRaw     = source.get();

    auto  destination    = std::make_unique<WorkspaceFolderStorage>(QStringLiteral("workspace-destination"));
    auto *destinationRaw = destination.get();

    auto *manager = NoteManager::instance();
    manager->registerStorage(std::move(source));
    manager->registerStorage(std::move(destination));
    const auto cleanup = qScopeGuard([manager, sourceRaw, destinationRaw]() {
        if (manager->storage(destinationRaw->systemName()) == destinationRaw)
            manager->unregisterStorage(destinationRaw);
        if (manager->storage(sourceRaw->systemName()) == sourceRaw)
            manager->unregisterStorage(sourceRaw);
    });
    QTRY_VERIFY(manager->notesIndex()->hasSnapshot(sourceRaw->systemName()));

    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    QVERIFY(workspace.openNote(sourceRaw->systemName(), note.id()));
    QTRY_VERIFY(workspace.editor());

    auto *shared     = workspace.editor();
    auto *standalone = drafts.acquireEditor(note);
    QVERIFY(standalone);
    QCOMPARE(shared, standalone);
    QCOMPARE(shared->viewLeaseCount(), 2);
    QCOMPARE(drafts.editingSessionCount(shared->draftId()), 2);

    shared->setText(QStringLiteral("Shared note\n\nChanged through manager"));
    QCOMPARE(standalone->text(), QStringLiteral("Shared note\n\nChanged through manager"));

    const auto draftId = shared->draftId();
    QVERIFY(workspace.moveNote(sourceRaw->systemName(), note.id(), destinationRaw->systemName()));
    QCOMPARE(workspace.editor(), shared);
    QCOMPARE(shared->draftId(), draftId);
    QCOMPARE(shared->storageId(), destinationRaw->systemName());
    QVERIFY(shared->noteId().isEmpty());
    QCOMPARE(shared->viewLeaseCount(), 2);
    QCOMPARE(drafts.editingSessionCount(draftId), 2);

    const auto moved = drafts.pendingDraft(draftId);
    QVERIFY2(moved, qPrintable(moved.error.message));
    QCOMPARE(moved.value.state, DraftRecord::Editing);
    QCOMPARE(moved.value.storageId, destinationRaw->systemName());
    QVERIFY(moved.value.remoteNoteId.isEmpty());
    QCOMPARE(moved.value.removeSourceStorageId, sourceRaw->systemName());
    QCOMPARE(moved.value.removeSourceNoteId, note.id());

    // Closing one host releases only its lease. The same live model and draft
    // remain active for the standalone view.
    QVERIFY(workspace.closeCurrentNote());
    QVERIFY(!workspace.editor());
    QCOMPARE(standalone->draftId(), draftId);
    QCOMPARE(standalone->viewLeaseCount(), 1);
    QCOMPARE(drafts.editingSessionCount(draftId), 1);
    QCOMPARE(drafts.liveEditorForDraft(draftId), standalone);

    QSignalSpy detachedTitleChanges(&workspace, &NotesWorkspaceController::currentTitleChanged);
    standalone->setText(QStringLiteral("Shared note\n\nStandalone keeps editing"));
    QCOMPARE(detachedTitleChanges.count(), 0);

    // Explicit deletion is different from move: it owns the lifecycle and
    // closes every view for the logical note before removing the source.
    QVERIFY(workspace.openNote(sourceRaw->systemName(), removed.id()));
    QTRY_VERIFY(workspace.editor());
    auto *deleteShared = workspace.editor();
    QCOMPARE(drafts.acquireEditor(removed), deleteShared);
    QCOMPARE(deleteShared->viewLeaseCount(), 2);
    QVERIFY(workspace.deleteNote(sourceRaw->systemName(), removed.id()));
    QVERIFY(!workspace.editor());
    QCOMPARE(drafts.editingSessionCountForNote(sourceRaw->systemName(), removed.id()), 0);

    QVERIFY(workspace.openNote(sourceRaw->systemName(), recycled.id()));
    QTRY_VERIFY(workspace.editor());
    auto *recycleShared = workspace.editor();
    QCOMPARE(drafts.acquireEditor(recycled), recycleShared);
    QCOMPARE(recycleShared->viewLeaseCount(), 2);
    QVERIFY(workspace.trashNote(sourceRaw->systemName(), recycled.id()));
    QVERIFY(!workspace.editor());
    QCOMPARE(drafts.editingSessionCountForNote(sourceRaw->systemName(), recycled.id()), 0);
    QVERIFY(catalog.catalog().isRecycled(sourceRaw->systemName(), recycled.id()));

    // Retargeting did not force publication/closure when the manager view
    // disappeared. Release the final test lease before unregistering storages.
    QCOMPARE(standalone->storageId(), destinationRaw->systemName());
    QPointer<NoteEditor> movedEditor(standalone);
    QVERIFY(standalone->close());
    QVERIFY(!drafts.liveEditorForDraft(draftId));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(movedEditor.isNull());
}

void NotesWorkspaceFoldersTest::bulkMoveReportsDurableDraftsWithPartialSourceFailure_data()
{
    QTest::addColumn<bool>("removeStorage");
    QTest::newRow("network failure") << false;
    QTest::newRow("source storage removed") << true;
}

void NotesWorkspaceFoldersTest::bulkMoveReportsDurableDraftsWithPartialSourceFailure()
{
    QFETCH(bool, removeStorage);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());

    const QString sourceId      = QStringLiteral("bulk-move-source");
    const QString destinationId = QStringLiteral("bulk-move-target");
    const QString availableId   = QStringLiteral("available");
    const QString offlineId     = QStringLiteral("offline");
    auto          source        = std::make_unique<WorkspaceFolderStorage>(sourceId);
    Note          available     = source->makeNote(availableId, QStringLiteral("Available"));
    available.setText(QStringLiteral("Note body"), Note::Markdown);
    source->notes           = { available, source->makeNote(offlineId, QStringLiteral("Offline")) };
    source->deferredLoadId  = offlineId;
    auto destination        = std::make_unique<WorkspaceFolderStorage>(destinationId);
    destination->deferSaves = true;

    auto *manager            = NoteManager::instance();
    auto *sourceStorage      = source.get();
    auto *destinationStorage = destination.get();
    manager->registerStorage(std::move(source));
    manager->registerStorage(std::move(destination));
    const auto cleanup = qScopeGuard([&] {
        if (manager->storage(destinationId) == destinationStorage)
            manager->unregisterStorage(destinationStorage);
        if (manager->storage(sourceId) == sourceStorage)
            manager->unregisterStorage(sourceStorage);
    });
    QTRY_VERIFY(manager->notesIndex()->hasSnapshot(sourceId));
    QTRY_VERIFY(manager->notesIndex()->hasSnapshot(destinationId));

    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    QSignalSpy               prepared(&workspace, &NotesWorkspaceController::noteMovesPrepared);
    const QVariantMap        availableSelection { { QStringLiteral("storageId"), sourceId },
                                                  { QStringLiteral("noteId"), availableId } };
    const QVariantMap        offlineSelection { { QStringLiteral("storageId"), sourceId },
                                                { QStringLiteral("noteId"), offlineId } };
    const QVariantList       selection { availableSelection, offlineSelection };
    QVERIFY(workspace.moveSelectedNotes(selection, destinationId));
    QVERIFY(workspace.movePreparationBusy());
    QVERIFY(sourceStorage->deferredLoad);

    QTRY_VERIFY(destinationStorage->deferredSave);
    QCOMPARE(prepared.count(), 0);
    QVERIFY(workspace.movePreparationBusy());
    QVERIFY(!workspace.moveSelectedNotes(selection, destinationId));

    const QString error
        = removeStorage ? QStringLiteral("The source storage is unavailable") : QStringLiteral("Source went offline");
    QVERIFY(!sourceStorage->note(availableId).isNull());
    if (removeStorage)
        manager->unregisterStorage(sourceStorage);
    else
        QVERIFY(sourceStorage->deferredLoad->fail({ StorageError::Network, error, true }));
    QCOMPARE(prepared.count(), 1);
    QCOMPARE(prepared.first().first().toList(), (QVariantList { availableSelection }));
    QVERIFY(!workspace.movePreparationBusy());
    QVERIFY(workspace.errorString().contains(error));
    QVERIFY(!drafts.hasPendingTransferFrom(sourceId, offlineId));

    const auto pending = drafts.pendingDrafts();
    QCOMPARE(pending.size(), 1);
    const auto &transfer = pending.first();
    QCOMPARE(transfer.state, DraftRecord::Publishing);
    QCOMPARE(transfer.body, available.text());
    QCOMPARE(transfer.removeSourceNoteId, availableId);
    QCOMPARE(transfer.removeSourceStorageId, sourceId);

    // The same durable transfer can be opened even while the backend waits
    // for an acknowledgement, and autosave keeps its original source.
    QVERIFY(workspace.openNote(destinationId, transfer.id.toString(QUuid::WithoutBraces)));
    auto *editor = workspace.editor();
    QVERIFY(editor);
    QCOMPARE(editor->draftId(), transfer.id);
    editor->setText(QStringLiteral("Available\n\nEdited while waiting"));
    QVERIFY(workspace.saveCurrentNote());
    const auto editing = drafts.editingDraft(transfer.id);
    QVERIFY2(editing, qPrintable(editing.error.message));
    QCOMPARE(editing.value.body, QStringLiteral("Edited while waiting"));
    QCOMPARE(editing.value.removeSourceNoteId, availableId);
}

void NotesWorkspaceFoldersTest::opensDurableDraftWithoutTargetStorage()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager         drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());

    auto  storage = std::make_unique<WorkspaceFolderStorage>(QStringLiteral("offline-draft-target"));
    auto  note    = storage->makeNote(QStringLiteral("remote-note"), QStringLiteral("Original"));
    auto *raw     = storage.get();
    auto *manager = NoteManager::instance();
    manager->registerStorage(std::move(storage));

    const auto draftId = drafts.acquireEditingSession(note);
    QVERIFY(!draftId.isNull());
    const auto saved = drafts.saveEditing(draftId, note, QStringLiteral("Recovered"), QStringLiteral("Durable body"),
                                          Note::Markdown);
    QVERIFY2(!saved, qPrintable(saved.message));
    QVERIFY(drafts.releaseEditingSession(draftId));

    manager->unregisterStorage(raw);
    QVERIFY(!manager->storage(QStringLiteral("offline-draft-target")));

    NotesWorkspaceController workspace(&catalog, &drafts, nullptr);
    QVERIFY(workspace.openNote(DraftManager::draftsStorageId(), draftId.toString(QUuid::WithoutBraces)));
    QTRY_VERIFY(workspace.editor());
    QCOMPARE(workspace.editor()->draftId(), draftId);
    QCOMPARE(workspace.editor()->text(), QStringLiteral("Recovered\n\nDurable body"));
    QVERIFY(workspace.editor()->storageId().isEmpty());
    QVERIFY(workspace.editor()->noteId() == QStringLiteral("remote-note"));
}

void NotesWorkspaceFoldersTest::backgroundTransferSurvivesWorkspaceAndRetry_data()
{
    QTest::addColumn<bool>("move");
    QTest::addColumn<bool>("live");
    QTest::newRow("move-and-reorder") << true << false;
    QTest::newRow("copy") << false << false;
    QTest::newRow("copy-clean-editor") << false << true;
}

void NotesWorkspaceFoldersTest::backgroundTransferSurvivesWorkspaceAndRetry()
{
    QFETCH(bool, move);
    QFETCH(bool, live);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    FolderCatalogManager catalog(makeCatalogStore(directory));
    DraftManager drafts(makeDraftStore(directory));
    QVERIFY(catalog.initialize());

    const QString sourceId = QStringLiteral("background-source");
    const QString targetId = QStringLiteral("background-target");
    const QString sourceNoteId = QStringLiteral("original");
    auto source = std::make_unique<WorkspaceFolderStorage>(sourceId);
    auto target = std::make_unique<WorkspaceFolderStorage>(targetId);
    auto *sourceStorage = source.get();
    auto *targetStorage = target.get();
    Note note = source->makeNote(sourceNoteId, QStringLiteral("Original"));
    const auto sourceFormat = move ? Note::Markdown : Note::PlainText;
    source->formats = { sourceFormat };
    note.setText(QStringLiteral("Body"), sourceFormat);
    source->notes = { note };
    if (!live)
        source->deferredLoadId = sourceNoteId;
    target->deferSaves = true;
    target->allowReorder = true;
    auto *manager = NoteManager::instance();
    manager->registerStorage(std::move(source));
    manager->registerStorage(std::move(target));
    const auto cleanup = qScopeGuard([&] {
        manager->unregisterStorage(targetStorage);
        manager->unregisterStorage(sourceStorage);
    });
    QTRY_VERIFY(manager->notesIndex()->hasSnapshot(sourceId));
    QTRY_VERIFY(manager->notesIndex()->hasSnapshot(targetId));

    auto workspace = std::make_unique<NotesWorkspaceController>(&catalog, &drafts, nullptr);
    const QUuid folder(workspace->createFolder(QStringLiteral("Transfer folder")));
    QVERIFY(!folder.isNull());
    QVERIFY(!catalog.assignNote(sourceId, sourceNoteId, folder));
    const QVariantList selection { QVariantMap { { QStringLiteral("storageId"), sourceId },
                                                { QStringLiteral("noteId"), sourceNoteId } } };
    if (live) {
        QVERIFY(workspace->openNote(sourceId, sourceNoteId));
        QTRY_VERIFY(workspace->editor());
        QVERIFY(!workspace->editor()->hasPersistedDraft());
    }
    QVERIFY(move ? workspace->moveNotes(selection, targetId, {}, false)
                 : workspace->copyNote(sourceId, sourceNoteId, targetId));
    QCOMPARE(workspace->busy(), !live);
    QPointer<NoteLoadJob> loading = sourceStorage->deferredLoad;
    workspace.reset();
    if (!live) {
        QVERIFY(loading);
        QVERIFY(loading->complete(note));
    }
    QTRY_VERIFY(targetStorage->deferredSave);
    const auto pending = drafts.pendingDrafts();
    QCOMPARE(pending.size(), 1);
    const auto draftId = pending.first().id;
    QCOMPARE(pending.first().folderId, folder);
    QCOMPARE(pending.first().body, note.text());
    QCOMPARE(pending.first().format, sourceFormat);
    QCOMPARE(targetStorage->lastRequestedFormat, Note::Markdown);
    QCOMPARE(drafts.hasPendingTransferFrom(sourceId, sourceNoteId), move);
    QCOMPARE(sourceStorage->removeCalls, 0);

    workspace = std::make_unique<NotesWorkspaceController>(&catalog, &drafts, nullptr);
    // Publication belongs to DraftManager, not to the operation/UI busy state.
    QVERIFY(!workspace->busy());
    QVERIFY(targetStorage->deferredSave->fail({ StorageError::Network, QStringLiteral("Offline"), true }));
    QTRY_VERIFY(!workspace->busy());
    const auto retry = drafts.pendingDraft(draftId);
    QVERIFY(retry);
    QCOMPARE(retry.value.state, DraftRecord::Retry);
    QVERIFY(retry.value.retryAt.isValid());
    workspace.reset();

    QVERIFY(!drafts.retryDraftNow(draftId));
    QTRY_VERIFY(targetStorage->deferredSave && targetStorage->deferredSave->state() == StorageJob::Running);
    // The provider returns its canonical identity but does not support native folders.
    Note saved = targetStorage->makeNote(QStringLiteral("published"), note.title());
    QVERIFY(saved.folderId().isNull());
    QVERIFY(targetStorage->deferredSave->complete(saved));
    if (move) {
        QTRY_COMPARE(targetStorage->reorderCalls, 1);
        QCOMPARE(targetStorage->reorderedNotes, QStringList { saved.id() });
        QTRY_COMPARE(sourceStorage->removeCalls, 1);
    } else {
        QCOMPARE(targetStorage->reorderCalls, 0);
        QCOMPARE(sourceStorage->removeCalls, 0);
    }
    QVERIFY(!drafts.pendingDraft(draftId));
    QCOMPARE(catalog.catalog().folderForNote(targetId, saved.id()), folder);
}

QTEST_MAIN(NotesWorkspaceFoldersTest)
#include "notesworkspacefolders_test.moc"
