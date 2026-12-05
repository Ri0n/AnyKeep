import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    property var cleanup: typeof mediaCleanupController !== "undefined" ? mediaCleanupController : null
    property var scheduler: typeof mediaDownloadScheduler !== "undefined" ? mediaDownloadScheduler : null
    property bool logVisible: false
    property bool ownersVisible: false
    property var workspace: typeof mediaOwnerWorkspace !== "undefined" ? mediaOwnerWorkspace : null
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
            Flow {
                id: actions
                Layout.fillWidth: true
                spacing: 6
                readonly property bool singleRow: root.width - 24 >= cleanButton.implicitWidth
                    + logButton.implicitWidth + ownersButton.implicitWidth + 2 * spacing

                Button {
                    id: cleanButton
                    objectName: "cleanMediaButton"
                    width: actions.singleRow ? implicitWidth : actions.width
                    text: qsTr("Clean up unused media")
                    enabled: root.cleanup !== null && !root.cleanup.busy
                    onClicked: root.cleanup.clean()
                }
                Button {
                    id: logButton
                    objectName: "viewMediaCleanupLog"
                    width: actions.singleRow ? implicitWidth : actions.width
                    text: root.logVisible ? qsTr("Hide cleanup log") : qsTr("View cleanup log")
                    enabled: root.cleanup !== null
                    onClicked: {
                        root.logVisible = !root.logVisible
                        if (root.logVisible)
                            root.ownersVisible = false
                    }
                }
                Button {
                    id: ownersButton
                    objectName: "viewMediaOwners"
                    width: actions.singleRow ? implicitWidth : actions.width
                    text: root.ownersVisible ? qsTr("Hide media owners") : qsTr("View media owners")
                    enabled: root.cleanup !== null
                    onClicked: {
                        root.ownersVisible = !root.ownersVisible
                        if (root.ownersVisible) {
                            root.logVisible = false
                            if (!root.cleanup.busy)
                                root.cleanup.inspectOwnership()
                        }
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
            model: root.ownersVisible && root.cleanup ? root.cleanup.ownership : []
            spacing: 4
            delegate: Pane {
                id: ownerRow
                required property var modelData
                readonly property bool canOpen: !!root.workspace && !root.workspace.busy
                    && !!modelData.storageId && !!modelData.actionNoteId
                readonly property bool canModify: canOpen && !!modelData.attachmentId

                function confirmRemoval(wholeNote) {
                    confirmOwnerAction.owner = modelData
                    confirmOwnerAction.deleteWholeNote = wholeNote
                    confirmOwnerAction.open()
                }

                Menu {
                    id: ownerMenu
                    MenuItem {
                        text: qsTr("Open note")
                        enabled: ownerRow.canOpen
                        onTriggered: root.openOwnerNoteRequested(ownerRow.modelData.storageId, ownerRow.modelData.actionNoteId)
                    }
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

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.RightButton
                    z: 2
                    onClicked: ownerMenu.popup()
                }
                width: Math.max(0, ownersList.width - ownersScrollBar.width)
                padding: 6
                readonly property string sourceLabel: {
                    const source = modelData.source
                    switch (source) {
                    case "live": return qsTr("Live media reference")
                    case "draft": return qsTr("Draft")
                    case "recovered-draft": return qsTr("Recovery draft")
                    case "ptf": return qsTr("PTF note")
                    case "jingle": return qsTr("Jingle publication")
                    case "locator": return qsTr("External attachment locator")
                    case "external": return qsTr("Protected external file")
                    case "remote": return qsTr("Unknown remote media source")
                    default: return source
                    }
                }

                contentItem: RowLayout {
                    TextArea {
                        id: details
                        Layout.fillWidth: true
                        readOnly: true
                        selectByMouse: true
                        textFormat: TextEdit.PlainText
                        wrapMode: TextEdit.WrapAnywhere
                        background: null
                        padding: 0
                        text: [sourceLabel, modelData.title, modelData.note, modelData.name,
                               modelData.kind + ": " + modelData.identity].filter(value => value.length).join("\n")
                    }
                    ToolButton {
                        Layout.alignment: Qt.AlignTop
                        text: "⋮"
                        Accessible.name: qsTr("Actions")
                        display: AbstractButton.TextOnly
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
