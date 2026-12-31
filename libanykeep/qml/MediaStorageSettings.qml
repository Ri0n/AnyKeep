import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    property var cleanup: typeof mediaCleanupController !== "undefined" ? mediaCleanupController : null
    property var scheduler: typeof mediaDownloadScheduler !== "undefined" ? mediaDownloadScheduler : null
    property string panel: ""
    readonly property bool logVisible: panel === "log"
    readonly property bool ownersVisible: panel === "owners"
    property var workspace: typeof mediaOwnerWorkspace !== "undefined" ? mediaOwnerWorkspace : null
    property var fileActions: typeof mediaOwnerFileActions !== "undefined" ? mediaOwnerFileActions : null
    readonly property var mediaModel: cleanup ? cleanup.mediaModel : null
    signal openOwnerNoteRequested(string storageId, string noteId)
    onOpenOwnerNoteRequested: (storageId, noteId) => {
        if (typeof mediaOwnerDesktopHost !== "undefined")
            mediaOwnerDesktopHost.openNoteDialog(storageId, noteId)
    }

    Dialog {
        id: confirmOwnerAction
        anchors.centerIn: parent
        width: Math.min(root.width - 24, 420)
        modal: true
        property var owner: null
        property bool deleteWholeNote: false
        title: deleteWholeNote ? qsTr("Delete note and attachments") : qsTr("Remove attachment")
        standardButtons: Dialog.Yes | Dialog.Cancel
        contentHeight: confirmationLabel.implicitHeight
        contentItem: Label {
            id: confirmationLabel
            width: confirmOwnerAction.availableWidth
            text: confirmOwnerAction.deleteWholeNote
                  ? qsTr("Permanently delete this note and all its attachments?")
                  : qsTr("Remove this attachment from the note? Shared files are kept until no notes use them.")
            wrapMode: Text.WordWrap
        }
        onAccepted: {
            const row = owner
            if (row && root.workspace)
                root.workspace.changeMediaOwner(row.storageId, row.actionNoteId, row.attachmentId,
                                                row.kind, row.identity, deleteWholeNote)
        }
    }
    implicitWidth: 560
    // The host can reserve enough space for the actual controls plus a useful
    // viewport, independently of the number of log entries.
    implicitHeight: controls.implicitHeight + 24
                    + (logVisible || ownersVisible ? 180 + layout.spacing : 0)

    ColumnLayout {
        id: layout
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8

        ColumnLayout {
            id: controls
            Layout.fillWidth: true
            spacing: 8

            Label { text: qsTr("Downloads"); font.bold: true }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Download rate limit (bytes/s). Zero means unlimited. Applies to new scheduled transfers, not active streams.")
            }
            RowLayout {
                Layout.fillWidth: true
                TextField {
                    id: rate
                    objectName: "mediaDownloadLimit"
                    Layout.fillWidth: true
                    text: root.scheduler ? String(root.scheduler.bandwidthLimitBytesPerSecond) : "0"
                    inputMethodHints: Qt.ImhDigitsOnly
                    validator: RegularExpressionValidator { regularExpression: /[0-9]{1,15}/ }
                }
                Button {
                    text: qsTr("Apply")
                    enabled: root.scheduler !== null && rate.acceptableInput
                    onClicked: root.scheduler.saveBandwidthLimit(Number(rate.text))
                }
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                opacity: 0.7
                text: qsTr("Download settings are saved immediately.")
            }

            Label { text: qsTr("Local media cleanup"); font.bold: true }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Unused local media is checked automatically. Files younger than 24 hours are retained.")
            }
            GridLayout {
                id: actionLayout
                Layout.fillWidth: true
                columnSpacing: 6
                rowSpacing: 6
                columns: 3
                // Use the host's available width rather than the grid's own
                // implicit width, which depends on its current arrangement.
                readonly property bool horizontal: root.width - 24 >= cleanButton.implicitWidth
                    + logButton.implicitWidth + ownersButton.implicitWidth + 2 * columnSpacing

                Button {
                    id: cleanButton
                    objectName: "cleanMediaButton"
                    Layout.row: 0
                    Layout.column: 0
                    Layout.columnSpan: actionLayout.horizontal ? 1 : 3
                    Layout.fillWidth: true
                    text: qsTr("Clean up unused media")
                    enabled: root.cleanup !== null && !root.cleanup.busy
                    onClicked: root.cleanup.clean()
                }
                Button {
                    id: logButton
                    objectName: "viewMediaCleanupLog"
                    Layout.row: actionLayout.horizontal ? 0 : 1
                    Layout.column: actionLayout.horizontal ? 1 : 0
                    Layout.columnSpan: actionLayout.horizontal ? 1 : 3
                    Layout.fillWidth: true
                    text: root.logVisible ? qsTr("Hide cleanup log") : qsTr("View cleanup log")
                    enabled: root.cleanup !== null
                    onClicked: root.panel = root.logVisible ? "" : "log"
                }
                Button {
                    id: ownersButton
                    objectName: "viewMediaOwners"
                    Layout.row: actionLayout.horizontal ? 0 : 2
                    Layout.column: actionLayout.horizontal ? 2 : 0
                    Layout.columnSpan: actionLayout.horizontal ? 1 : 3
                    Layout.fillWidth: true
                    //: Owners are notes, drafts or internal references retaining a media file, not filesystem users.
                    text: root.ownersVisible ? qsTr("Hide media owners") : qsTr("View media owners")
                    enabled: root.cleanup !== null
                    onClicked: {
                        root.panel = root.ownersVisible ? "" : "owners"
                        if (root.ownersVisible && !root.cleanup.busy)
                            root.cleanup.inspectOwnership()
                    }
                }
            }
            ProgressBar {
                Layout.fillWidth: true
                visible: root.cleanup !== null && root.cleanup.busy
                indeterminate: true
            }
            Label {
                Layout.fillWidth: true
                text: root.cleanup ? root.cleanup.status : ""
                visible: text.length > 0
                wrapMode: Text.WrapAnywhere
            }
            ProgressBar {
                Layout.fillWidth: true
                visible: root.ownersVisible && !!root.fileActions && root.fileActions.mediaExportBusy
                indeterminate: true
            }
            Label {
                Layout.fillWidth: true
                visible: root.ownersVisible && !!root.fileActions && text.length > 0
                text: root.fileActions ? root.fileActions.mediaExportError : ""
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
            }
            RowLayout {
                visible: root.ownersVisible
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: root.cleanup ? root.cleanup.ownershipStatus : ""
                }
                Button {
                    text: qsTr("Refresh")
                    enabled: root.cleanup !== null && !root.cleanup.busy
                             && (!root.workspace || !root.workspace.busy)
                    onClicked: root.cleanup.inspectOwnership()
                }
            }
            Label {
                Layout.fillWidth: true
                visible: root.ownersVisible && root.workspace && root.workspace.errorString.length > 0
                text: root.workspace ? root.workspace.errorString : ""
                wrapMode: Text.WordWrap
                textFormat: Text.PlainText
            }
        }
        ListView {
            id: ownersList
            objectName: "mediaOwnersList"
            visible: root.ownersVisible
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 100
            Layout.preferredHeight: 180
            clip: true
            model: root.cleanup ? root.cleanup.ownership : []
            spacing: 4
            delegate: Pane {
                id: ownerRow
                required property var modelData
                readonly property bool canOpen: !!root.workspace && !root.workspace.busy
                    && !!modelData.storageId && !!modelData.actionNoteId
                readonly property bool canModify: canOpen && !!modelData.attachmentId
                    && !!root.cleanup && !root.cleanup.busy && modelData.kind !== "partial"

                readonly property var fileInfo: root.mediaModel && modelData.mediaToken
                    ? root.mediaModel.fileInfo(modelData.mediaToken) : ({})
                readonly property bool canViewFile: !!root.cleanup && !root.cleanup.busy
                    && !!root.fileActions && !root.fileActions.mediaExportBusy && fileInfo.viewAvailable === true
                readonly property bool canAccessFile: !!root.cleanup && !root.cleanup.busy
                    && !!root.fileActions && !root.fileActions.mediaExportBusy && fileInfo.localAvailable === true

                function confirmRemoval(wholeNote) {
                    confirmOwnerAction.owner = modelData
                    confirmOwnerAction.deleteWholeNote = wholeNote
                    confirmOwnerAction.open()
                }

                AdaptiveMenu {
                    id: ownerMenu
                    MenuItem {
                        text: qsTr("Open note")
                        enabled: ownerRow.canOpen
                        onTriggered: root.openOwnerNoteRequested(ownerRow.modelData.storageId, ownerRow.modelData.actionNoteId)
                    }
                    MenuItem {
                        objectName: "viewOwnedMedia"
                        text: qsTr("View file")
                        enabled: ownerRow.canViewFile
                        onTriggered: root.fileActions.openMedia(root.mediaModel, ownerRow.modelData.mediaToken,
                            Qt.resolvedUrl("editor/blocks/MediaPlayerWindow.qml"))
                    }
                    MenuItem {
                        objectName: "saveOwnedMedia"
                        text: qsTr("Save As…")
                        enabled: ownerRow.canAccessFile && !!root.fileActions
                        onTriggered: root.fileActions.saveMediaAs(root.mediaModel, ownerRow.modelData.mediaToken)
                    }
                    MenuSeparator {}
                    MenuItem {
                        text: qsTr("Remove attachment")
                        enabled: ownerRow.canModify
                        onTriggered: ownerRow.confirmRemoval(false)
                    }
                    MenuItem {
                        text: qsTr("Delete note and attachments")
                        enabled: ownerRow.canModify
                        onTriggered: ownerRow.confirmRemoval(true)
                    }
                    MenuSeparator {}
                    MenuItem {
                        text: qsTr("Copy")
                        onTriggered: {
                            details.selectAll()
                            details.copy()
                            details.deselect()
                        }
                    }
                }

                width: Math.max(0, ownersList.width - ownersScrollBar.width)
                padding: 6
                readonly property string sourceLabel: {
                    const source = modelData.source
                    switch (source) {
                    //: An in-memory reference that prevents media garbage collection.
                    case "live": return qsTr("Live media reference")
                    case "draft": return qsTr("Draft")
                    case "recovered-draft": return qsTr("Recovery draft")
                    case "ptf": return qsTr("PTF note")
                    case "jingle": return qsTr("Jingle publication")
                    //: Stored descriptor locating an attachment outside the encrypted media store.
                    case "locator": return qsTr("External attachment locator")
                    //: Protected from automatic garbage collection, not necessarily encrypted.
                    case "external": return qsTr("Protected external file")
                    case "remote": return qsTr("Unknown remote media source")
                    default: return source
                    }
                }

                contentItem: RowLayout {
                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: ownerMenu.popup()
                    }
                    // Read-only rows need selection, but no styled input toolbar.
                    TextEdit {
                        id: details
                        objectName: "mediaOwnerDetails"
                        Layout.minimumWidth: 0
                        Layout.minimumHeight: Math.ceil(contentHeight)
                        Layout.fillWidth: true
                        readOnly: true
                        selectByMouse: true
                        textFormat: TextEdit.PlainText
                        wrapMode: TextEdit.WrapAnywhere
                        font: ownerRow.font
                        color: ownerRow.palette.text
                        selectionColor: ownerRow.palette.highlight
                        selectedTextColor: ownerRow.palette.highlightedText
                        text: {
                            const row = ownerRow.modelData
                            return [ownerRow.sourceLabel, row.title, row.note, row.name, row.kind + ": " + row.identity]
                                .filter(value => !!value).join("\n")
                        }
                    }
                    ToolButton {
                        Layout.alignment: Qt.AlignTop
                        objectName: "mediaOwnerActions"
                        Accessible.name: qsTr("Actions")
                        contentItem: ThemedIcon {
                            themeName: "__bundled__"
                            fallbackName: "view-more-vertical-symbolic.svg"
                            recolorFallback: true
                            pixelSize: 20
                        }
                        ToolTip.visible: hovered
                        ToolTip.text: Accessible.name
                        onClicked: ownerMenu.popup()
                    }
                }
            }
            ScrollBar.vertical: ScrollBar { id: ownersScrollBar; objectName: "mediaOwnersScrollBar" }
        }
        ActivityLogView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.logVisible
            Layout.minimumHeight: 100
            Layout.preferredHeight: 180
            textObjectName: "mediaCleanupLog"
            logText: root.cleanup ? root.cleanup.activityLog : ""
        }
        Item { Layout.fillHeight: true; visible: !root.logVisible && !root.ownersVisible }
    }
}
