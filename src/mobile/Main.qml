pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: window

    width: 420
    height: 760
    visible: true
    title: qsTr("AnyKeep")
    Material.theme: mobileApp.darkColorScheme ? Material.Dark : Material.Light

    readonly property bool canNavigateBack: mobileApp.sharePending || backupDialog.visible || navigation.depth > 1
                                           || Boolean(navigation.currentItem && navigation.currentItem.canHandleBack)

    // Qt 6.12 treats Android Back as a navigation request. An unhandled
    // back key/gesture backgrounds the activity without emitting onClosing.
    // A window-level shortcut works even when a text editor has focus.
    Shortcut {
        sequences: ["Back"]
        enabled: Qt.platform.os === "android" && window.canNavigateBack
        onActivated: window.navigateBack()
    }

    function navigateBack() {
        if (mobileApp.sharePending) {
            if (!mobileApp.shareBusy)
                mobileApp.cancelPendingShare()
            return
        }
        if (backupDialog.visible) {
            if (!mobileApp.backupController.busy)
                backupDialog.close()
            return
        }
        const page = navigation.currentItem
        if (page && typeof page.handleBack === "function" && page.handleBack())
            return
        if (navigation.depth <= 1)
            return
        if (page && typeof page.closeEditor === "function")
            page.closeEditor()
        else
            navigation.pop()
    }

    // Called by the shared XMPP setup host only after the user finishes a
    // successful key synchronization. Pop all settings pages back to Notes.
    // The root notes view is already visible if the wizard opened on startup.
    function disableXmppStorageAfterRecovery() {
        // Finish/close the modal recovery flow before the plugin shutdown
        // unregisters its storage and destroys the wizard controller.
        Qt.callLater(function() {
            mobileApp.disableXmppStorage()
        })
    }

    function showNotesAfterXmppKeyResolution() {
        // A recovery dialog can also appear while a note is being edited.
        // Only leave Settings; never silently discard an editor or its state.
        const page = navigation.currentItem
        if (navigation.depth > 1 && page && page.returnToNotesAfterXmppKeyResolution === true)
            navigation.pop(null, StackView.Immediate)
    }

    StackView {
        id: navigation
        anchors.fill: parent
        initialItem: RootPage {
            onOpenSettings: navigation.push(settingsHub)
        }
    }

    BackupDialog {
        id: backupDialog
        controller: mobileApp.backupController
        documentMode: true
        onCheckpointRequested: {
            if (mobileApp.currentNoteEditor)
                mobileApp.saveCurrentNote()
        }
        onExportDocumentRequested: (name) => mobileApp.requestBackupDocument(name, false, true)
        onExportFolderRequested: mobileApp.requestBackupDocument("", true, true)
        onRestoreFolderRequested: mobileApp.requestBackupDocument("", true, false)
        onRestoreFileRequested: mobileApp.requestBackupDocument("", false, false)
    }

    DialogHost {
        dialogService: mobileApp.dialogs
    }

    Connections {
        target: mobileApp
        function onCurrentNoteEditorChanged() {
            if (mobileApp.currentNoteEditor) {
                const page = navigation.currentItem
                if (navigation.depth === 1) {
                    navigation.push(noteEditor, { "editor": mobileApp.currentNoteEditor })
                } else if (page && typeof page.editor !== "undefined"
                           && page.editor !== mobileApp.currentNoteEditor) {
                    navigation.pop(null, StackView.Immediate)
                    navigation.push(noteEditor, { "editor": mobileApp.currentNoteEditor })
                }
                return
            }
            // A note can be removed from the list, another window or during
            // synchronization. Never leave a page bound to a discarded editor.
            // Defer so an explicit Back request from the editor cannot pop
            // the next page a second time.
            const page = navigation.currentItem
            if (page && typeof page.closeEditor === "function") {
                Qt.callLater(function() {
                    if (navigation.currentItem === page && !mobileApp.currentNoteEditor)
                        navigation.pop()
                })
            }
        }
        function onBackupDocumentSelected(url, exporting, directory) {
            if (!backupDialog.visible)
                return
            if (exporting && directory)
                backupDialog.exportFolder = url
            else if (exporting)
                backupDialog.exportToDocument(url)
            else
                backupDialog.chooseSource(url)
        }
        function onSharePendingChanged() {
            if (!mobileApp.sharePending)
                return
            // Show the standard notes list as the share target picker.
            if (mobileApp.currentNoteEditor)
                mobileApp.closeCurrentNote()
            navigation.pop(null, StackView.Immediate)
        }
        function onOperationFailed(message) {
            mobileApp.dialogs.inform(qsTr("AnyKeep"), message)
        }
        function onOperationCompleted(message) {
            mobileApp.dialogs.inform(qsTr("Done"), message)
        }
    }

    Connections {
        target: Qt.application
        function onStateChanged() {
            if (Qt.application.state === Qt.ApplicationActive) {
                mobileApp.processPendingLaunchIntent()
                mobileApp.processPendingShareIntent()
                return
            }
            if (!mobileApp.currentNoteEditor)
                return
            const page = navigation.currentItem
            if (page && typeof page.checkpointEditor === "function")
                page.checkpointEditor()
            else
                mobileApp.saveCurrentNote()
        }
    }

    Component.onCompleted: {
        mobileApp.processPendingLaunchIntent()
        mobileApp.processPendingShareIntent()
        if (mobileApp.currentNoteEditor && navigation.depth === 1)
            navigation.push(noteEditor, { "editor": mobileApp.currentNoteEditor })
    }

    onClosing: function(close) {
        if (!window.canNavigateBack)
            return
        close.accepted = false
        window.navigateBack()
    }

    Component {
        id: noteEditor
        NoteEditorPage {
            onBackRequested: navigation.pop()
        }
    }

    Component {
        id: settingsHub
        SettingsHubPage {
            property bool returnToNotesAfterXmppKeyResolution: true
            onBackRequested: navigation.pop()
            onOpenGeneral: navigation.push(appSettings)
            onOpenDrafts: navigation.push(draftsPage)
            onOpenBackup: backupDialog.open()
            onOpenMediaStorage: navigation.push(mediaSettings)
            onOpenStorages: navigation.push(storagesSettings)
            onOpenPlugins: navigation.push(pluginsSettings)
        }
    }

    Component {
        id: draftsPage
        DraftsPage {
            onBackRequested: navigation.pop()
            onDraftOpened: {
                navigation.pop(null, StackView.Immediate)
                navigation.push(noteEditor, { "editor": mobileApp.currentNoteEditor })
            }
        }
    }

    Component {
        id: appSettings
        AppSettingsPage { property bool returnToNotesAfterXmppKeyResolution: true; onBackRequested: navigation.pop() }
    }

    Component {
        id: mediaSettings
        Page {
            property bool returnToNotesAfterXmppKeyResolution: true
            header: ToolBar {
                RowLayout {
                    anchors.fill: parent
                    ToolButton { text: qsTr("‹"); font.pixelSize: 27; Accessible.name: qsTr("Back"); onClicked: navigation.pop() }
                    Label { Layout.fillWidth: true; text: qsTr("Media storage"); font.pixelSize: 20; font.bold: true; horizontalAlignment: Text.AlignHCenter }
                    Item { Layout.preferredWidth: 40 }
                }
            }
            MediaStorageSettings {
                anchors.fill: parent
                cleanup: mobileApp.mediaCleanup
                scheduler: mobileApp.mediaScheduler
                workspace: mobileApp.workspace
                fileActions: mobileApp.editorPlatformBackend
                onOpenOwnerNoteRequested: (storageId, noteId) => {
                    navigation.pop(null, StackView.Immediate)
                    mobileApp.workspace.openNote(storageId, noteId)
                }
            }
        }
    }

    Component {
        id: storagesSettings
        StoragesPage {
            property bool returnToNotesAfterXmppKeyResolution: true
            onBackRequested: navigation.pop()
            onOpenSettings: (storageId, storageName) => navigation.push(storageSettings, {
                "storageId": storageId,
                "storageName": storageName
            })
        }
    }

    Component {
        id: pluginsSettings
        PluginsPage {
            property bool returnToNotesAfterXmppKeyResolution: true
            onBackRequested: navigation.pop()
            onOpenSettings: (pluginId, pluginName) => navigation.push(pluginSettings, {
                "pluginId": pluginId,
                "pluginName": pluginName
            })
        }
    }

    Component {
        id: pluginSettings
        PluginSettingsPage {
            property bool returnToNotesAfterXmppKeyResolution: true
            onBackRequested: navigation.pop()
        }
    }

    Connections {
        target: mobileApp.workspace
        function onStorageSettingsRequested(storageId) {
            const storage = mobileApp.workspace.storages.find(function(item) { return item.storageId === storageId })
            if (storage)
                navigation.push(storageSettings, { "storageId": storageId, "storageName": storage.name })
        }
    }

    Component {
        id: storageSettings
        StorageSettingsPage {
            property bool returnToNotesAfterXmppKeyResolution: true
            onBackRequested: navigation.pop()
        }
    }
}
