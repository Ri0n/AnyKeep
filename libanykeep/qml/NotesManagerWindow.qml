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
        if (!managerPage.closeWorkspace()) {
            close.accepted = false
            return
        }
        if (typeof notesWorkspace.clearTrashUndo === "function")
            notesWorkspace.clearTrashUndo()
        else if (typeof notesWorkspace.clearFolderTrashUndo === "function")
            notesWorkspace.clearFolderTrashUndo()
    }
}
