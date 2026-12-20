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
            if (mobileApp.shareCanCancel)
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

    function showCurrentEditor() {
        if (!mobileApp.currentNoteEditor || mobileApp.sharePending)
            return
        const page = navigation.currentItem
        if (navigation.depth === 1) {
            navigation.push(noteEditor, { "editor": mobileApp.currentNoteEditor })
        } else if (page && typeof page.editor !== "undefined"
                   && page.editor !== mobileApp.currentNoteEditor) {
            navigation.pop(null, StackView.Immediate)
            navigation.push(noteEditor, { "editor": mobileApp.currentNoteEditor })
        }
    }

    function closeForExternalNavigation() {
        if (!mobileApp.currentNoteEditor)
            return true
        const page = navigation.currentItem
        return page && typeof page.closeForExternalNavigation === "function"
                ? page.closeForExternalNavigation() : mobileApp.closeCurrentNote()
    }

    function startPendingShare() {
        if (!mobileApp.canStartPendingShare())
            return false
        // Flush the IME and checkpoint through the normal close path before
        // taking a queued request or changing the navigation stack.
        if (!closeForExternalNavigation())
            return false
        if (!mobileApp.processPendingShareIntent())
            return false
        navigation.pop(null, StackView.Immediate)
        return true
    }

    function finishDeferredClose() {
        if (mobileApp.currentNoteEditor && mobileApp.shouldCloseEditorAfterOperation()
                && closeForExternalNavigation())
            navigation.pop(null, StackView.Immediate)
    }

    function handleActivation() {
        if (startPendingShare() || mobileApp.sharePending)
            return
        mobileApp.processPendingLaunchIntent()
        showCurrentEditor()
        if (navigation.depth === 1)
            mobileApp.offerRecovery()
    }

    Connections {
        target: mobileApp
        function onShareRequestAvailable() { window.startPendingShare() }
        function onExternalOperationFinished() { window.finishDeferredClose() }
        function onCurrentNoteEditorChanged() {
            if (mobileApp.sharePending)
                return
            if (mobileApp.currentNoteEditor) {
                window.showCurrentEditor()
                return
            }
            // An explicit close may already pop the page. Only remove the
            // page that used the released editor, never a later page.
            const page = navigation.currentItem
            if (page && typeof page.closeEditor === "function") {
                Qt.callLater(function() {
                    if (navigation.currentItem === page && !mobileApp.currentNoteEditor)
                        navigation.pop()
                    if (!window.startPendingShare() && navigation.depth === 1)
                        mobileApp.offerRecovery()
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
            if (mobileApp.sharePending)
                return
            window.showCurrentEditor()
            window.finishDeferredClose()
            if (!window.startPendingShare() && navigation.depth === 1)
                mobileApp.offerRecovery()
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
                window.handleActivation()
                return
            }
            if (!mobileApp.currentNoteEditor)
                return
            if (mobileApp.shouldCloseEditorOnBackground()) {
                // A normal background/lock is a logical close on the phone.
                // DraftManager performs routing and makes the final draft
                // publishable; a failed close must retain its editor.
                if (window.closeForExternalNavigation())
                    navigation.pop(null, StackView.Immediate)
                return
            }
            const page = navigation.currentItem
            if (page && typeof page.checkpointEditor === "function")
                page.checkpointEditor()
            else
                mobileApp.saveCurrentNote()
        }
    }

    Component.onCompleted: handleActivation()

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
