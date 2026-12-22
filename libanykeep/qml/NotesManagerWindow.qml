import QtQuick
import QtQuick.Controls

ApplicationWindow {
    id: window

    width: 1180
    height: 760
    minimumWidth: 720
    minimumHeight: 440
    visible: false
    title: qsTr("Note Manager (%1)").arg(notesWorkspace.noteCount)
    property alias navigationWidth: managerPage.navigationWidth
    property alias viewMode: managerPage.viewMode
    property alias collapsedStorageIds: managerPage.collapsedStorageIds

    function insertionRowAtPoint(x, y) { return managerPage.insertionRowAtPoint(x, y) }
    function flushEditorChanges() { managerPage.flushEditorChanges() }
    function closeWorkspace() { return managerPage.closeWorkspace() }

    NotesManagerPage {
        id: managerPage
        anchors.fill: parent
        workspace: notesWorkspace
        platformBackend: desktopEditorPlatform
        desktopActions: desktopNoteActions
        speechController: desktopSpeech
        updateController: anykeepUpdates
        embeddedEditor: true
        backupAvailable: true
        onBackupRequested: backupDialog.open()
    }

    BackupDialog {
        id: backupDialog
        parent: window.contentItem
        controller: notesBackup
        onCheckpointRequested: managerPage.flushEditorChanges()
        onExportFolderRequested: {
            const url = notesManagerHost.chooseBackupDirectory(true)
            if (url.toString().length > 0)
                exportFolder = url
        }
        onRestoreFolderRequested: {
            const url = notesManagerHost.chooseBackupDirectory(false)
            if (url.toString().length > 0)
                chooseSource(url)
        }
        onRestoreFileRequested: {
            const url = notesManagerHost.chooseBackupArchive()
            if (url.toString().length > 0)
                chooseSource(url)
        }
    }

    onActiveChanged: {
        if (active)
            managerPage.reloadEditor()
        else
            managerPage.checkpointEditor()
    }

    onClosing: function(close) {
        if (notesBackup.busy) {
            close.accepted = false
            return
        }
        if (!notesManagerHost.canCloseWorkspace() || !managerPage.closeWorkspace()) {
            close.accepted = false
            return
        }
        if (!notesManagerHost.acceptClose()) {
            close.accepted = false
            return
        }
        if (typeof notesWorkspace.clearTrashUndo === "function")
            notesWorkspace.clearTrashUndo()
        else if (typeof notesWorkspace.clearFolderTrashUndo === "function")
            notesWorkspace.clearFolderTrashUndo()
    }
}
