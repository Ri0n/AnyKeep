import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: root
    objectName: "backupDialog"
    required property var controller
    property bool documentMode: false
    property bool showExportLog: false
    signal exportDocumentRequested(string name)
    property url exportFolder: ""
    property url restoreSource: ""
    property var sourceInfo: ({ valid: false, encrypted: false, description: "" })
    signal checkpointRequested()
    signal exportFolderRequested()
    signal restoreFolderRequested()
    signal restoreFileRequested()

    title: qsTr("Backup and restore")
    modal: true
    anchors.centerIn: parent
    width: Math.min(760, parent ? parent.width - 24 : 760)
    height: Math.min(660, parent ? parent.height - 24 : 660)
    closePolicy: controller.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
    standardButtons: Dialog.NoButton

    function chooseSource(url) {
        restoreSource = url
        sourceInfo = controller.inspectSource(url)
        restorePassword.clear()
        controller.clearMessage()
    }

    function exportToDocument(url) {
        if (!visible)
            return
        if (controller.startDocumentExport(url, encryptBox.checked, exportPassword.text)) {
            showExportLog = true
            exportPassword.clear()
            confirmation.clear()
        }
    }

    onOpened: {
        showExportLog = false
        controller.clearMessage()
        backupName.text = "AnyKeep-" + Qt.formatDateTime(new Date(), "yyyyMMdd-HHmmss")
    }
    onClosed: {
        exportPassword.clear()
        confirmation.clear()
        restorePassword.clear()
    }

    contentItem: ColumnLayout {
        spacing: 12

        TabBar {
            id: tabs
            Layout.fillWidth: true
            enabled: !root.controller.busy
            onCurrentIndexChanged: if (!root.controller.busy) root.showExportLog = false
            TabButton { text: qsTr("Export") }
            TabButton { text: qsTr("Restore") }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: root.controller.previewReady ? 2
                          : root.controller.busy || root.showExportLog ? 3 : tabs.currentIndex

            ScrollView {
                id: exportScroll
                clip: true
                contentWidth: availableWidth
                ColumnLayout {
                    width: exportScroll.availableWidth
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: qsTr("Export notes, drafts, available attachments and folders from your configured storages. Notes in the Recycle Bin are excluded.")
                    }
                    Button {
                        visible: !root.documentMode || !archiveBox.checked
                        text: qsTr("Choose destination folder…")
                        onClicked: root.exportFolderRequested()
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WrapAnywhere
                        visible: !root.documentMode || !archiveBox.checked
                        text: root.exportFolder.toString()
                    }
                    Label { text: qsTr("Backup name") }
                    TextField {
                        id: backupName
                        objectName: "backupName"
                        Layout.fillWidth: true
                        selectByMouse: true
                    }
                    CheckBox {
                        id: encryptBox
                        objectName: "backupEncrypt"
                        text: qsTr("Encrypt")
                        onToggled: {
                            if (!checked) {
                                exportPassword.clear()
                                confirmation.clear()
                            }
                        }
                    }
                    CheckBox {
                        id: archiveBox
                        objectName: "backupArchive"
                        text: qsTr("Archive")
                        checked: root.documentMode
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: archiveBox.checked
                              ? (encryptBox.checked ? qsTr("Encrypt the entire ZIP archive.")
                                                   : qsTr("Create a standard ZIP file."))
                              : (encryptBox.checked ? qsTr("Create an encrypted PTF directory.")
                                                   : qsTr("Create a readable PTF directory."))
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WrapAnywhere
                        text: qsTr("Output: %1").arg(root.controller.destinationName(backupName.text,
                                                                                   archiveBox.checked, encryptBox.checked))
                    }
                    TextField {
                        id: exportPassword
                        objectName: "backupExportPassword"
                        Layout.fillWidth: true
                        visible: encryptBox.checked
                        placeholderText: qsTr("Backup password")
                        echoMode: TextInput.Password
                        inputMethodHints: Qt.ImhHiddenText | Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                    }
                    TextField {
                        id: confirmation
                        objectName: "backupPasswordConfirmation"
                        Layout.fillWidth: true
                        visible: encryptBox.checked
                        placeholderText: qsTr("Confirm password")
                        echoMode: TextInput.Password
                        inputMethodHints: Qt.ImhHiddenText | Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: encryptBox.checked
                        wrapMode: Text.WordWrap
                        text: qsTr("Keep this password safe. It is required to restore the backup.")
                    }
                }
            }

            ColumnLayout {
                spacing: 8
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: qsTr("Choose a backup file or directory. Its format is detected automatically.")
                }
                RowLayout {
                    Button {
                        text: qsTr("Choose file…")
                        onClicked: root.restoreFileRequested()
                    }
                    Button {
                        text: qsTr("Choose directory…")
                        onClicked: root.restoreFolderRequested()
                    }
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    text: root.restoreSource.toString()
                }
                Label {
                    Layout.fillWidth: true
                    visible: root.restoreSource.toString().length > 0
                    text: root.sourceInfo.description
                }
                TextField {
                    id: restorePassword
                    Layout.fillWidth: true
                    visible: root.sourceInfo.encrypted
                    placeholderText: qsTr("Backup password")
                    echoMode: TextInput.Password
                    inputMethodHints: Qt.ImhHiddenText | Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: qsTr("Recovery creates local drafts for your review. It does not overwrite or publish existing notes.")
                }
                Item { Layout.fillHeight: true }
            }

            ColumnLayout {
                spacing: 8
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: qsTr("Choose what to recover. All notes are initially skipped; recovered notes remain drafts.")
                }
                Button {
                    text: qsTr("Recover all as drafts")
                    onClicked: root.controller.selectAllDrafts()
                }
                ListView {
                    id: preview
                    objectName: "backupRestorePreview"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    spacing: 8
                    model: root.controller
                    ScrollBar.vertical: ScrollBar {}
                    delegate: ColumnLayout {
                        id: row
                        required property int index
                        required property string noteTitle
                        required property string origin
                        required property string comparison
                        required property int recoveryAction
                        required property string destinationStorageId
                        width: preview.width - 12
                        spacing: 4
                        Label {
                            Layout.fillWidth: true
                            font.bold: true
                            text: row.noteTitle || qsTr("Untitled")
                            elide: Text.ElideRight
                        }
                        Label {
                            Layout.fillWidth: true
                            text: [row.origin, row.comparison].filter(function(s) { return s.length > 0 }).join(" — ")
                            wrapMode: Text.WordWrap
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            ComboBox {
                                Layout.fillWidth: true
                                model: [qsTr("Skip"), qsTr("Keep draft"), qsTr("Create copy")]
                                currentIndex: row.recoveryAction
                                onActivated: root.controller.setAction(row.index, currentIndex)
                            }
                            ComboBox {
                                Layout.fillWidth: true
                                enabled: row.recoveryAction !== 0
                                model: root.controller.destinations
                                textRole: "name"
                                valueRole: "id"
                                currentIndex: {
                                    // currentValue is read-only on Qt 6.4.
                                    const destinations = root.controller.destinations
                                    for (let i = 0; i < destinations.length; ++i) {
                                        if (destinations[i].id === row.destinationStorageId)
                                            return i
                                    }
                                    return -1
                                }
                                onActivated: root.controller.setDestination(row.index, currentValue)
                            }
                        }
                        Rectangle {
                            Layout.fillWidth: true
                            implicitHeight: 1
                            color: root.palette.mid
                        }
                    }
                }
                CheckBox {
                    id: importFolders
                    text: qsTr("Import folder structure")
                    checked: true
                }
                CheckBox {
                    id: acceptIncomplete
                    visible: root.controller.incomplete
                    text: qsTr("I accept that this backup is incomplete")
                }
            }

            ColumnLayout {
                Item { Layout.fillHeight: true; visible: !root.showExportLog }
                Label {
                    Layout.fillWidth: true
                    visible: root.controller.busy
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    text: root.controller.phaseText
                }
                ProgressBar {
                    Layout.fillWidth: true
                    visible: root.controller.busy
                    indeterminate: root.controller.progress < 0
                    value: Math.max(0, root.controller.progress)
                }
                Label {
                    visible: root.showExportLog
                    text: qsTr("Backup activity")
                    font.bold: true
                }
                ScrollView {
                    visible: root.showExportLog
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    contentWidth: availableWidth
                    TextArea {
                        objectName: "backupActivityLog"
                        readOnly: true
                        selectByMouse: true
                        textFormat: TextEdit.PlainText
                        wrapMode: TextEdit.Wrap
                        text: root.controller.exportLog
                        onTextChanged: cursorPosition = length
                    }
                }
                Item { Layout.fillHeight: true; visible: !root.showExportLog }
            }
        }

        Label {
            Layout.fillWidth: true
            visible: text.length > 0
            wrapMode: Text.WordWrap
            text: root.controller.message
        }

        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            Button {
                text: root.controller.busy ? qsTr("Cancel") : qsTr("Close")
                onClicked: root.controller.busy ? root.controller.cancel() : root.close()
            }
            Button {
                objectName: "backupStart"
                visible: !root.controller.busy || root.controller.previewReady
                highlighted: true
                text: root.controller.previewReady ? qsTr("Recover")
                      : root.showExportLog ? qsTr("New backup")
                      : tabs.currentIndex === 0 ? qsTr("Export") : qsTr("Inspect backup")
                enabled: root.showExportLog && !root.controller.busy ? true : root.controller.previewReady
                         ? (!root.controller.incomplete || acceptIncomplete.checked)
                         : tabs.currentIndex === 0
                           ? (((root.documentMode && archiveBox.checked) || root.exportFolder.toString().length > 0) && backupName.text.trim().length > 0
                              && (!encryptBox.checked || (exportPassword.text.length > 0
                                                          && exportPassword.text === confirmation.text)))
                           : (root.sourceInfo.valid && (!root.sourceInfo.encrypted || restorePassword.text.length > 0))
                onClicked: {
                    if (root.controller.previewReady) {
                        root.controller.apply(importFolders.checked, acceptIncomplete.checked)
                    } else if (root.showExportLog) {
                        root.showExportLog = false
                        root.controller.clearMessage()
                    } else if (tabs.currentIndex === 0) {
                        root.checkpointRequested()
                        if (root.documentMode && archiveBox.checked) {
                            root.exportDocumentRequested(root.controller.destinationName(backupName.text, true, encryptBox.checked))
                        } else if (root.controller.startExport(root.exportFolder, backupName.text, archiveBox.checked,
                                                        encryptBox.checked, exportPassword.text)) {
                            root.showExportLog = true
                            exportPassword.clear()
                            confirmation.clear()
                        }
                    } else {
                        root.checkpointRequested()
                        acceptIncomplete.checked = false
                        if (root.controller.startRestore(root.restoreSource, restorePassword.text))
                            restorePassword.clear()
                    }
                }
            }
        }
    }
}
