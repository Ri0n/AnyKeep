#pragma once

#include <QObject>

class NotesManagerQmlTest : public QObject {
    Q_OBJECT

private slots:
    void loadsNotesManagerQmlShell();
    void managerCloseReleasesHostAndRestoresViewState();
    void notesManagerFoldersTabInstantiatesInOwnerContext();
    void noteUpdatesKeepVisibleRowsAndCollapsedStorages();
    void groupedRowsRetainUniqueIdentityAcrossPages_data();
    void groupedRowsRetainUniqueIdentityAcrossPages();
    void recentDragChangesTheNoteTimestamp_data();
    void recentDragChangesTheNoteTimestamp();
    void notesManagerContextMenusAndSelectionWork();
    void mobileStorageLongPressOpensContextActions();
    void mobileNoteMenuStartsSelectionExplicitly();
    void notesManagerInternalDragsWork();
    void notesManagerVirtualizedDragsWork();
    void recentNoteSwipeClosesEveryDeleteAction();
    void touchNoteCollectionDistinguishesTapScrollAndHold();
    void notesManagerOutsideDropRecyclesOrPermanentlyDeletes();
    void flatNoteCollectionUsesSharedTreeDragAnimation();
    void genericReorderUsesOutsideDropHandler();
    void foldersPageUsesInlineRenameAndSharedDragLifecycle();
    void mobileFolderCreationDialogCollectsFlagsBeforeCommit();
    void folderInlineRenameSurvivesDelegateReuseInQuickWindow();
    void foldersPageOffersEmptyRecycleBinAction();
    void folderPickerMenuBuildsTheCompleteFolderTree();
    void editorToolbarFolderPickerAssignsTheActiveNote();
};
