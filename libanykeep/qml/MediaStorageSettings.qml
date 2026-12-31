import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    property var cleanup: typeof mediaCleanupController !== "undefined" ? mediaCleanupController : null
    property var scheduler: typeof mediaDownloadScheduler !== "undefined" ? mediaDownloadScheduler : null
    component ActionsIcon: ThemedIcon {
        themeName: "__bundled__"
        fallbackName: "view-more-vertical-symbolic.svg"
        recolorFallback: true
        pixelSize: 20
    }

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
        width: Math.max(1, Math.min(root.width - 24, 420))
        modal: true
        property var owner: null
        property bool deleteWholeNote: false
        title: deleteWholeNote ? qsTr("Delete note and attachments") : qsTr("Remove attachment")
        standardButtons: Dialog.Yes | Dialog.Cancel
        implicitHeight: contentHeight + topPadding + bottomPadding + (header ? header.implicitHeight : 0) + (footer ? footer.implicitHeight : 0) + 2 * spacing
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
            visible: !root.ownersVisible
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
                    text: qsTr("Manage files")
                    enabled: root.cleanup !== null && !root.cleanup.busy
                    onClicked: {
                        root.panel = "owners"
                        if (!manager.busy)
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
        }

        ColumnLayout {
            id: manager
            visible: root.ownersVisible
            Layout.fillWidth: true
            Layout.fillHeight: true
            readonly property bool downloading: !!root.mediaModel && root.mediaModel.downloading
            readonly property bool busy: !root.cleanup || root.cleanup.busy || downloading
            property string downloadError
            Connections {
                target: root.mediaModel
                function onDownloadFinished(error) {
                    manager.downloadError = error
                    if (root.ownersVisible && !root.cleanup.busy)
                        root.cleanup.inspectOwnership()
                }
            }
            property var selection: ({})
            readonly property var tokens: Object.keys(selection)
            readonly property var matches: {
                const filter = category.currentIndex
                return (root.ownersVisible && root.cleanup ? (root.cleanup.files || []) : []).filter(file =>
                    filter === 1 ? file.used : filter === 2 ? !file.used :
                    filter === 3 ? file.problem : filter === 4 ? file.partial :
                    filter === 5 ? file.problem && !file.used : true)
            }
            readonly property var eligible: matches.filter(file => !!file.removalToken)
            readonly property string selectedSize: Qt.locale().formattedDataSize(
                tokens.reduce((sum, token) => sum + selection[token], 0))
            onMatchesChanged: selection = ({})

            function usageRows(owners) {
                const rows = []
                const purposes = new Set()
                const publications = new Set()
                for (const row of owners) {
                    if (row.source === "jingle" && row.title && row.attachmentId)
                        publications.add(row.attachmentId + "/" + row.title)
                }
                for (const row of owners) {
                    if (!(row.source || "").startsWith("live:")) {
                        rows.push(row)
                        continue
                    }
                    if (row.source === "live:jingle" && publications.has(row.attachmentId + "/" + row.title))
                        continue
                    purposes.add(row.source.slice(5))
                }
                if (purposes.size)
                    rows.push({ source: "live", purposes: Array.from(purposes).sort() })
                return rows
            }

            function purposeLabel(purpose) {
                switch (purpose) {
                case "viewer": return qsTr("Media viewer")
                case "playback": return qsTr("Playback session")
                case "editor": return qsTr("Note editor")
                case "note": return qsTr("Note in memory")
                case "draft": return qsTr("Draft in memory")
                case "transfer": return qsTr("Attachment transfer")
                case "export": return qsTr("File export")
                case "import": return qsTr("Imported attachment")
                case "cache": return qsTr("Download cache")
                case "download": return qsTr("Media download")
                case "jingle": return qsTr("XMPP file sharing (Jingle)")
                default: return qsTr("Media reader")
                }
            }

            function ownerTitle(row) {
                const source = row.source || ""
                switch (source) {
                case "draft": return row.title ? qsTr("Draft “%1”").arg(row.title) : qsTr("Draft")
                case "recovered-draft": return row.title ? qsTr("Recovery draft “%1”").arg(row.title) : qsTr("Recovery draft")
                case "jingle": return qsTr("XMPP file sharing (Jingle)")
                case "live": return qsTr("In use by AnyKeep")
                case "locator": return qsTr("External attachment")
                case "external": return qsTr("Protected external file")
                case "remote": return qsTr("Unknown remote media source")
                default:
                    if (source === "ptf" || source.startsWith("cache:"))
                        return row.title ? qsTr("Note “%1”").arg(row.title) : qsTr("Untitled note")
                    return qsTr("Other reference")
                }
            }

            function ownerDescription(row) {
                const source = row.source || ""
                switch (source) {
                case "live": return (row.purposes || []).map(p => manager.purposeLabel(p)).join(" · ")
                case "jingle": {
                    const note = row.noteTitle ? qsTr("Note “%1”").arg(row.noteTitle) : ""
                    return [row.storageName, note, qsTr("Kept for sharing on request. This does not indicate an active transfer.")]
                        .filter(Boolean).join(" · ")
                }
                case "locator": return qsTr("An attachment links to this file outside the media store.")
                case "external": return qsTr("Cleanup never deletes the original file.")
                case "remote": return qsTr("The provider could not identify which cached files are safe to remove.")
                case "recovered-draft": return qsTr("Kept so the draft can be recovered.")
                default: {
                    const role = row.kind === "poster" ? qsTr("Video preview")
                        : row.kind === "partial" ? qsTr("Cached download") : qsTr("Attachment")
                    const storage = row.storageName || (source.startsWith("cache:") ? qsTr("Local copy of a synced note")
                        : source === "ptf" ? qsTr("Text file storage") : "")
                    return [storage, role].filter(Boolean).join(" · ")
                }
                }
            }

            function status(file) {
                switch (file.state) {
                case "authentication": return qsTr("Authentication failed. A different key may be needed.")
                case "invalid": return qsTr("Invalid file structure")
                case "damaged": return qsTr("Content verification failed")
                case "unknown": return qsTr("Unknown format")
                case "unreadable": return qsTr("Read error")
                case "verified": return qsTr("Verified")
                case "unchecked": return qsTr("Content not checked")
                case "remote": return qsTr("Remote reference")
                case "available": return qsTr("Available locally")
                case "missing": return qsTr("Local file missing")
                case "cache": return qsTr("Partial cache")
                case "cached": return qsTr("Cached")
                default: return qsTr("Reference")
                }
            }

            Dialog {
                id: confirmFiles
                objectName: "confirmMediaDeletion"
                parent: Overlay.overlay
                anchors.centerIn: parent
                width: Math.max(1, Math.min(460, root.width - 24))
                modal: true
                title: qsTr("Delete local files?")
                standardButtons: Dialog.Yes | Dialog.Cancel
                property var pending: []
                property string sizeText
                implicitHeight: contentHeight + topPadding + bottomPadding + (header ? header.implicitHeight : 0) + (footer ? footer.implicitHeight : 0) + 2 * spacing
                contentHeight: warning.implicitHeight
                contentItem: Label {
                    id: warning
                    width: confirmFiles.availableWidth
                    wrapMode: Text.Wrap
                    text: qsTr("Permanently delete %1 unused files (%2)? Authentication may fail if the original key is missing. Changed files and files with new owners will be skipped.").arg(confirmFiles.pending.length).arg(confirmFiles.sizeText)
                }
                onAccepted: root.cleanup.removeUnused(pending)
            }

            RowLayout {
                Button { text: qsTr("Back"); onClicked: root.panel = "" }
                Item { Layout.fillWidth: true }
                Button {
                    text: qsTr("Refresh")
                    enabled: !manager.busy
                    onClicked: root.cleanup.inspectOwnership()
                }
                Button {
                    text: qsTr("Verify files")
                    enabled: !manager.busy
                    onClicked: root.cleanup.verifyMedia()
                }
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: root.cleanup ? root.cleanup.ownershipStatus : ""
            }
            Button {
                visible: manager.downloading
                text: qsTr("Cancel download")
                onClicked: root.mediaModel.cancelDownload()
            }
            ProgressBar {
                Layout.fillWidth: true
                visible: manager.busy || (!!root.fileActions && root.fileActions.mediaExportBusy)
                indeterminate: visible
            }
            Label {
                Layout.fillWidth: true
                visible: text.length > 0
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: manager.downloadError || (root.fileActions && root.fileActions.mediaExportError)
                      || (root.workspace && root.workspace.errorString) || ""
            }
            RowLayout {
                ComboBox {
                    id: category
                    objectName: "mediaFilter"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    model: [qsTr("All"), qsTr("In use"), qsTr("Unused"), qsTr("Problems"),
                            qsTr("Partial cache"), qsTr("Unused with errors")]
                }
                Button {
                    objectName: "selectUnusedMedia"
                    enabled: !manager.busy && manager.eligible.length > 0
                    text: manager.tokens.length && manager.tokens.length === manager.eligible.length
                        ? qsTr("Clear") : qsTr("Select all")
                    onClicked: {
                        const picked = {}
                        if (manager.tokens.length !== manager.eligible.length)
                            for (const file of manager.eligible)
                                picked[file.removalToken] = file.bytes
                        manager.selection = picked
                    }
                }
                Button {
                    objectName: "removeUnusedMedia"
                    enabled: !manager.busy && manager.tokens.length > 0
                    text: qsTr("Delete (%1)").arg(manager.tokens.length)
                    onClicked: {
                        confirmFiles.pending = manager.tokens.slice()
                        confirmFiles.sizeText = manager.selectedSize
                        confirmFiles.open()
                    }
                }
            }
            Label {
                visible: !manager.busy && ownersList.count === 0
                text: qsTr("No matching files")
                Layout.alignment: Qt.AlignHCenter
            }
            ListView {
                id: ownersList
                objectName: "mediaOwnersList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: manager.matches
                ScrollBar.vertical: ScrollBar { id: ownersScrollBar; objectName: "mediaOwnersScrollBar" }
                delegate: Pane {
                    id: card
                    required property var modelData
                    readonly property var file: modelData
                    readonly property var owners: file.owners || []
                    readonly property var info: root.mediaModel && file.mediaToken && !file.problem
                        ? root.mediaModel.fileInfo(file.mediaToken) : ({})
                    readonly property bool canAccess: !manager.busy && !!root.fileActions
                        && !root.fileActions.mediaExportBusy
                    width: Math.max(0, ownersList.width - ownersScrollBar.width)
                    padding: 8
                    background: Rectangle {
                        color: card.palette.base
                        radius: 6
                        border.color: card.file.problem ? card.palette.highlight : card.palette.mid
                    }
                    contentItem: ColumnLayout {
                        RowLayout {
                            CheckBox {
                                visible: !!card.file.removalToken
                                enabled: !manager.busy
                                Accessible.name: qsTr("Select file")
                                checked: !!card.file.removalToken && card.file.removalToken in manager.selection
                                onToggled: {
                                    const copy = Object.assign({}, manager.selection)
                                    if (checked)
                                        copy[card.file.removalToken] = card.file.bytes
                                    else
                                        delete copy[card.file.removalToken]
                                    manager.selection = copy
                                }
                            }
                            ThemedIcon {
                                visible: card.width > 400
                                themeName: card.file.icon || "application-octet-stream"
                                fallbackName: "folder-symbolic.svg"
                                recolorFallback: true
                                pixelSize: 32
                                Layout.preferredWidth: 32
                                Layout.preferredHeight: 32
                            }
                            TextEdit {
                                id: details
                                objectName: "mediaOwnerDetails"
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                Layout.minimumHeight: Math.ceil(contentHeight)
                                readOnly: true
                                selectByMouse: true
                                textFormat: TextEdit.PlainText
                                wrapMode: TextEdit.WrapAnywhere
                                color: card.palette.text
                                font.bold: true
                                text: card.file.name || ((card.file.format || qsTr("File")) + " · "
                                    + (card.file.id || card.file.identity || "").slice(0, 14) + "…")
                            }
                            ToolButton {
                                objectName: "viewOwnedMedia"
                                visible: !!root.fileActions && card.info.viewAvailable === true
                                enabled: card.canAccess
                                Accessible.name: qsTr("View file")
                                ToolTip.visible: hovered
                                ToolTip.text: Accessible.name
                                contentItem: ThemedIcon {
                                    themeName: "view-visible"
                                    fallbackName: "view-visible-symbolic.svg"
                                    recolorFallback: true
                                    pixelSize: 20
                                }
                                onClicked: root.fileActions.openMedia(root.mediaModel, card.file.mediaToken,
                                    Qt.resolvedUrl("editor/blocks/MediaPlayerWindow.qml"))
                            }
                            ToolButton {
                                objectName: "mediaOwnerActions"
                                Accessible.name: qsTr("Actions")
                                contentItem: ActionsIcon {}
                                onClicked: fileMenu.popup()
                                AdaptiveMenu {
                                    id: fileMenu
                                    MenuItem {
                                        objectName: "saveOwnedMedia"
                                        text: qsTr("Save As…")
                                        enabled: card.canAccess && card.info.localAvailable === true
                                        onTriggered: root.fileActions.saveMediaAs(root.mediaModel, card.file.mediaToken)
                                    }
                                    MenuItem {
                                        text: qsTr("Download missing data")
                                        enabled: !manager.busy && !!root.mediaModel && !!card.file.remoteToken
                                            && !card.file.available && card.file.logicalSize > 0
                                        onTriggered: {
                                            manager.downloadError = ""
                                            root.mediaModel.downloadMissing(card.file.remoteToken)
                                        }
                                    }
                                    MenuItem {
                                        text: qsTr("Copy file ID")
                                        onTriggered: { identifier.selectAll(); identifier.copy(); identifier.deselect() }
                                    }
                                }
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WrapAnywhere
                            textFormat: Text.PlainText
                            opacity: 0.8
                            text: [card.file.mime || card.file.format,
                                   card.file.bytes !== undefined ? Qt.locale().formattedDataSize(card.file.bytes) :
                                   card.file.logicalSize > 0 ? Qt.locale().formattedDataSize(card.file.logicalSize) : "",
                                   card.file.modified ? card.file.modified.toLocaleString(Qt.locale(), Locale.ShortFormat) : ""]
                                .filter(Boolean).join(" · ")
                            visible: text.length > 0
                        }
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            font.bold: !!card.file.problem
                            text: manager.status(card.file) + " · " + (card.file.used ? qsTr("In use")
                                : card.file.recent ? qsTr("Protected for 24 hours")
                                : card.file.removalToken ? qsTr("Unused") : qsTr("Protected"))
                        }
                        ToolButton {
                            id: expand
                            objectName: "showMediaUsage"
                            visible: card.owners.length > 0
                            checkable: true
                            onCheckedChanged: if (!checked) technical.checked = false
                            text: (checked ? "▾ " : "▸ ") + qsTr("Where this file is used")
                        }
                        Repeater {
                            model: expand.checked ? manager.usageRows(card.owners) : []
                            delegate: RowLayout {
                                id: owner
                                required property var modelData
                                readonly property var row: modelData
                                readonly property bool canOpen: !!root.workspace && !root.workspace.busy
                                    && !!row.storageId && !!row.actionNoteId
                                readonly property bool canModify: canOpen && !!row.attachmentId
                                    && !manager.busy && row.kind !== "partial"
                                function confirmRemoval(wholeNote) {
                                    confirmOwnerAction.owner = row
                                    confirmOwnerAction.deleteWholeNote = wholeNote
                                    confirmOwnerAction.open()
                                }
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    Layout.leftMargin: 12
                                    spacing: 2
                                    Label {
                                        objectName: "mediaUsageTitle"
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        wrapMode: Text.Wrap
                                        textFormat: Text.PlainText
                                        font.bold: true
                                        text: manager.ownerTitle(owner.row)
                                    }
                                    Label {
                                        objectName: "mediaUsageDescription"
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        wrapMode: Text.Wrap
                                        textFormat: Text.PlainText
                                        opacity: 0.8
                                        text: manager.ownerDescription(owner.row)
                                    }
                                }
                                ToolButton {
                                    contentItem: ActionsIcon {}
                                    visible: owner.canOpen
                                    Accessible.name: qsTr("Actions")
                                    onClicked: ownerMenu.popup()
                                    AdaptiveMenu {
                                        id: ownerMenu
                                        MenuItem {
                                            text: qsTr("Open note")
                                            enabled: owner.canOpen
                                            onTriggered: root.openOwnerNoteRequested(owner.row.storageId, owner.row.actionNoteId)
                                        }
                                        MenuItem {
                                            text: qsTr("Remove attachment")
                                            enabled: owner.canModify
                                            onTriggered: owner.confirmRemoval(false)
                                        }
                                        MenuItem {
                                            text: qsTr("Delete note and attachments")
                                            enabled: owner.canModify
                                            onTriggered: owner.confirmRemoval(true)
                                        }
                                    }
                                }
                            }
                        }
                        ToolButton {
                            id: technical
                            objectName: "showMediaIdentifiers"
                            visible: expand.checked || !card.owners.length
                            checkable: true
                            text: (checked ? "▾ " : "▸ ") + qsTr("Technical details")
                        }
                        TextEdit {
                            id: identifier
                            objectName: "mediaFileId"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            visible: technical.visible && technical.checked
                            readOnly: true
                            selectByMouse: true
                            textFormat: TextEdit.PlainText
                            wrapMode: TextEdit.WrapAnywhere
                            color: card.palette.text
                            text: card.file.id || card.file.identity || ""
                        }
                        TextEdit {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            visible: identifier.visible && card.owners.length > 0
                            readOnly: true
                            selectByMouse: true
                            textFormat: TextEdit.PlainText
                            wrapMode: TextEdit.WrapAnywhere
                            color: card.palette.text
                            text: visible ? card.owners.map(row => [
                                [row.source, row.kind].filter(Boolean).join(" · "),
                                row.storageId ? qsTr("Storage ID — %1").arg(row.storageId) : "",
                                row.note && row.source !== "locator" ? qsTr("Note ID — %1").arg(row.note) : "",
                                (row.source === "jingle" || row.source === "live:jingle") ? qsTr("Publication ID — %1").arg(row.title) : "",
                                row.attachmentId || row.source === "locator"
                                    ? qsTr("Attachment ID — %1").arg(row.attachmentId || row.note) : ""
                            ].filter(Boolean).join("\n")).join("\n\n") : ""
                        }
                    }
                }
            }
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
