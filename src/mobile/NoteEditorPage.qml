pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "shared" as Shared

Page {
    id: root
    // The player lives at the window root, outside the note's scene subtree.
    opacity: editorPane.blockEditor.mediaFullScreen ? 0 : 1

    required property var editor
    property double deleteRequestId: 0
    readonly property var keyboardInsets: Shared.KeyboardInsetsImpl {}
    readonly property bool hasNativeKeyboardInsets:
        typeof nativeKeyboardInsets !== "undefined" && nativeKeyboardInsets !== null
        && nativeKeyboardInsets.available
    // The Android keyboard may overlap the Qt window instead of resizing it.
    // Work in content-item coordinates so the action strip never hides beneath
    // the IME, with no double offset on devices using adjustResize. Prefer the
    // native insets animation bridge; the Qt rectangle fallback also needs the
    // Android physical-pixel to scene-unit conversion.
    readonly property real keyboardTop: {
        const area = root.contentItem
        if (!area)
            return 0
        if (root.hasNativeKeyboardInsets)
            return keyboardInsets.keyboardTopFromWindow(area, nativeKeyboardInsets.keyboardTop)
        return keyboardInsets.keyboardTop(area, Qt.inputMethod.keyboardRectangle,
                                          Qt.inputMethod.visible, Qt.platform.os,
                                          Screen.devicePixelRatio)
    }
    signal backRequested()

    function checkpointEditor() { return editorPane.checkpointEditor() }
    function trashEditor() {
        // Unlike the desktop dialog, Android can still have IME/composition
        // changes in the QML text delegate. Commit them before preparing the
        // canonical durable recycle snapshot.
        if (!checkpointEditor())
            return
        // The recycle operation can synchronously close the editor even if
        // committing its folder assignment subsequently fails.
        const storageId = root.editor.storageId
        const noteId = root.editor.noteId
        if (mobileApp.workspace.trashNote(storageId, noteId)) {
            root.backRequested()
        } else {
            const message = mobileApp.workspace.errorString
                    || qsTr("The note could not be moved to the Recycle Bin.")
            mobileApp.dialogs.inform(qsTr("Delete note"), message)
        }
    }
    function requestTrashEditor() {
        if (!mobileApp.askBeforeDelete) {
            trashEditor()
            return
        }
        deleteRequestId = mobileApp.dialogs.confirm(
                    qsTr("Delete note"),
                    qsTr("Move this note to Trash?"),
                    qsTr("Delete"), qsTr("Cancel"), true)
    }
    function closeEditor() {
        if (mobileApp.fileImportBusy) {
            mobileApp.cancelFileImport()
            return
        }
        if (editorPane.blockEditor.mediaFullScreen) {
            editorPane.blockEditor.exitMediaFullScreen()
            return
        }
        if (mobileApp.workspace.loading) {
            mobileApp.workspace.cancelPendingOpen()
            return
        }
        if (mobileApp.workspace.hasPreviousNote()) {
            if (checkpointEditor())
                mobileApp.workspace.returnToPreviousNote()
            return
        }
        if (editorPane.closeEditor())
            backRequested()
    }
    function closeForExternalNavigation() {
        if (editorPane.blockEditor.mediaFullScreen)
            editorPane.blockEditor.exitMediaFullScreen()
        return editorPane.closeEditor()
    }
    function shareEditor() {
        if (checkpointEditor())
            mobileApp.shareCurrentNote()
    }
    function exportEditor() {
        if (checkpointEditor())
            mobileApp.exportCurrentNote()
    }

    EditorActionController {
        id: editorActions
        editorBackend: root.editor
        blockEditor: editorPane.blockEditor
        platformBackend: mobileApp.editorPlatformBackend
    }

    header: MobileNoteTopBar {
        enabled: !mobileApp.fileImportBusy
        editorBackend: root.editor
        actions: editorActions
        shortcutVisible: mobileApp.homeScreenShortcutAvailable
                         && root.editor && root.editor.noteId.length > 0
        onBackRequested: root.closeEditor()
        onShareRequested: root.shareEditor()
        onExportRequested: root.exportEditor()
        onFindRequested: editorPane.openFind()
        onDeleteRequested: root.requestTrashEditor()
        onAddToHomeScreenRequested: {
            if (root.checkpointEditor())
                mobileApp.addCurrentNoteToHomeScreen()
        }
    }

    MobileNoteActionBar {
        id: actionBar
        objectName: "floatingEditorActionBar"
        parent: root.contentItem
        width: parent.width
        z: 2
        y: Math.max(0, root.keyboardTop - height)
        editorBackend: root.editor
        enabled: !mobileApp.fileImportBusy
        actions: editorActions
        voiceAvailable: mobileApp.microphoneAvailable
                        && (!mobileApp.speechController || !mobileApp.speechController.busy)
        voiceBusy: mobileApp.microphoneBusy
        voiceRecording: mobileApp.microphoneRecording
        voiceModeSwitchVisible: mobileApp.microphoneModeSwitchVisible
        voiceMode: mobileApp.microphoneMode
        voiceStatus: mobileApp.speechController ? mobileApp.speechController.statusText : ""
        onVoiceRequested: mobileApp.requestVoiceInput(editorPane.blockEditor.insertionBlockIndex())
        onVoiceCancelRequested: {
            if (mobileApp.speechController)
                mobileApp.speechController.cancel()
        }
        onVoiceModeRequested: mode => mobileApp.setMicrophoneMode(mode)
    }

    // Normal picker imports use the same progress/cancel state as shares,
    // while the editor remains visible and the insertion row stays stable.
    Pane {
        id: importStatus
        parent: root.contentItem
        anchors.top: parent.top
        width: parent.width
        visible: mobileApp.fileImportBusy
        height: visible ? implicitHeight : 0
        contentItem: RowLayout {
            BusyIndicator {
                Layout.preferredWidth: 24
                Layout.preferredHeight: 24
                running: importStatus.visible
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: mobileApp.fileImportProgress
            }
            Button {
                text: qsTr("Cancel")
                onClicked: mobileApp.cancelFileImport()
            }
        }
    }

    NoteEditorPane {
        id: editorPane
        onOpenLinkedNote: (storageId, noteId) => {
            if (root.checkpointEditor())
                mobileApp.workspace.openLinkedNote(storageId, noteId)
        }
        enabled: !mobileApp.fileImportBusy
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: importStatus.bottom
        anchors.bottom: actionBar.top
        editor: root.editor
        platformBackend: mobileApp.editorPlatformBackend
        folderWorkspace: mobileApp.workspace
        saveHandler: function() { return mobileApp.saveCurrentNote() }
        closeHandler: function() { return mobileApp.closeCurrentNote() }
        toolbarVisible: false
        compactToolbar: true
        audioTranscriptionController: mobileApp.speechController
        onCheckpointFailed: message => mobileApp.dialogs.inform(qsTr("AnyKeep"), message)
    }

    Connections {
        target: mobileApp
        function onSpeechRecognized(text) { editorPane.insertTextAtCursor(text) }
    }

    Connections {
        target: mobileApp.dialogs
        function onCompleted(requestId, accepted) {
            if (requestId !== root.deleteRequestId)
                return
            root.deleteRequestId = 0
            if (accepted)
                root.trashEditor()
        }
    }
}
