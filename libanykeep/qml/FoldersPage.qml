pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "notelist" as NoteList
import "reorder" as Reorder
import "shared" as Shared

Item {
    id: root

    required property var workspace
    readonly property var keyboardInsets: Shared.KeyboardInsetsImpl {}
    property bool touchActions: false
    property bool embeddedEditor: true
    property bool shareTargetMode: false
    property real toolbarRightMargin: 0
    property string currentStorageId: ""
    property string currentNoteId: ""
    property var checkpointHandler: null
    property var outsideNotesDropHandler: null
    property var selectionController: localSelection
    property string selectedFolderId: ""
    property bool unsortedSelected: false
    property string editingFolderId: ""
    property string contextFolderId: ""
    property string contextFolderTitle: ""
    property bool contextFolderCollapsed: false
    property bool contextFolderFavorite: false
    property bool contextFolderArchived: false
    property bool contextFolderSystem: false
    property int contextFolderNoteCount: 0
    property string pendingContextRenameFolderId: ""

    readonly property var selectedNotes: folderList.selectedNotes
    readonly property bool dragging: folderList.dragging
    readonly property int previewCount: folderList.previewCount
    readonly property bool dragSelectionSuppressed: folderList.dragSelectionSuppressed
    readonly property real draggedExtent: folderList.draggedExtent
    readonly property bool committingDrop: folderList.committingDrop

    signal noteActivated(string storageId, string noteId, string title)
    signal noteStandaloneRequested(string storageId, string noteId)
    signal noteMenuRequested(string storageId, string noteId, string title, point position, var descriptor)

    NoteList.NoteSelectionController {
        id: localSelection
    }

    Reorder.HierarchyDropPolicy {
        id: hierarchyDropPolicy
    }

    Timer {
        id: renameFocusTimer

        interval: 16
        repeat: true
        property string folderId: ""
        property int attemptsRemaining: 0
        onTriggered: {
            if (root.editingFolderId !== folderId || attemptsRemaining <= 0) {
                stop()
                return
            }
            --attemptsRemaining
            const modelRow = root.workspace.folderNotesModel.rowForFolder(folderId)
            if (modelRow < 0)
                return
            folderList.revealRow(modelRow)
            const item = folderList.itemAtRow(modelRow)
            if (item && !item.inReusePool && item.visible
                    && String(item.folderId) === folderId
                    && item.editing && item.focusRenameField()) {
                stop()
            }
        }
    }

    onShareTargetModeChanged: {
        if (!shareTargetMode)
            return
        selectedFolderId = ""
        unsortedSelected = false
        editingFolderId = ""
    }

    function normalizedFolderId(value) {
        const folderId = String(value || "")
        // QModel roles normally expose Unsorted as an empty string.  Treat a
        // serialized null QUuid equivalently: some delegates can retain it
        // briefly while their model row changes during an animated drop.
        return folderId === "00000000-0000-0000-0000-000000000000" ? "" : folderId
    }

    function assignmentFolderFor(item) {
        if (!item || item.groupKind === "unsorted")
            return ""
        return normalizedFolderId(item.folderId)
    }

    function noteDropBoundaries(view, payload, items) {
        return view.trailingBoundaries(items, function(item) {
            return {
                assignmentFolderId: item
                        ? root.assignmentFolderFor(item) : ""
            }
        }, true)
    }

    function remainingFolderGroups(view, items) {
        return view.remainingItems(items || view.visibleItems()).filter(
                    function(item) {
                        return item.groupRow && item.groupKind === "folder"
                    })
    }

    function folderDropBoundaries(view, payload, items) {
        const groups = remainingFolderGroups(view, items)
        return view.trailingBoundaries(items, function(item) {
            let insertion = 0
            if (item) {
                while (insertion < groups.length
                       && Number(groups[insertion].rowIndex)
                          <= Number(item.rowIndex)) {
                    ++insertion
                }
            }
            return {
                groupInsertionIndex: insertion,
                parentFolderId: "",
                beforeFolderId: groups.length > 0
                        ? String(groups[0].folderId) : "",
                targetDepth: 0
            }
        }, true)
    }

    function dropBoundaries(view, payload, items) {
        return payload && payload.kind === "group"
                ? folderDropBoundaries(view, payload, items)
                : noteDropBoundaries(view, payload, items)
    }

    function updateDropTarget(view, payload, boundary, pointerX, pointerY) {
        view.groupDropTargetDepth = -1
        if (!payload || payload.kind !== "group" || !boundary)
            return
        const groups = remainingFolderGroups(view, view.visibleItems())
        const insertion = Math.max(
                    0, Math.min(groups.length,
                                Number(boundary.groupInsertionIndex || 0)))
        const previous = insertion > 0 ? groups[insertion - 1] : null
        const maximumDepth = previous ? Number(previous.itemDepth) + 1 : 0
        const targetDepth = hierarchyDropPolicy.depthFromDrag(
                    pointerX, view.dragStartPointerX,
                    Number(payload.sourceDepth || 0), 18,
                    maximumDepth, false)
        const target = hierarchyDropPolicy.treeTarget(
                    groups, insertion, targetDepth,
                    function(item) { return item.folderId },
                    function(item) { return item.parentFolderId },
                    function(item) { return item.itemDepth })
        boundary.parentFolderId = target.parentId
        boundary.beforeFolderId = target.beforeId
        boundary.targetDepth = target.depth
        view.groupDropTargetDepth = target.depth
    }

    function canMoveFolderTo(payload, parentFolderId, beforeFolderId) {
        if (!payload || String(payload.groupId).length === 0)
            return false
        return payload.descendantGroupIds.indexOf(String(parentFolderId)) < 0
                && payload.descendantGroupIds.indexOf(String(beforeFolderId)) < 0
    }

    function commitDrop(payload, boundary, directTarget) {
        if (!payload) {
            console.warn("[folder-dnd] commit rejected: missing payload")
            return false
        }
        if (payload.kind === "group") {
            const parentFolderId = directTarget
                    ? String(directTarget.folderId) : String(boundary ? boundary.parentFolderId || "" : "")
            const beforeFolderId = directTarget
                    ? "" : String(boundary ? boundary.beforeFolderId || "" : "")
            if (!canMoveFolderTo(payload, parentFolderId, beforeFolderId)) {
                console.warn("[folder-dnd] folder move rejected",
                             "folder=", payload.groupId,
                             "parent=", parentFolderId,
                             "before=", beforeFolderId)
                return false
            }
            const moved = workspace.moveFolderBefore(payload.groupId, parentFolderId, beforeFolderId)
            console.info("[folder-dnd] folder move requested",
                         "folder=", payload.groupId,
                         "parent=", parentFolderId,
                         "before=", beforeFolderId,
                         "accepted=", moved)
            return moved
        }

        if (payload.kind !== "notes" || !payload.notes || payload.notes.length === 0) {
            console.warn("[folder-dnd] note assignment rejected: empty note payload",
                         "kind=", payload.kind)
            return false
        }
        const folderId = directTarget
                ? assignmentFolderFor(directTarget)
                : root.normalizedFolderId(boundary ? boundary.assignmentFolderId : "")
        console.info("[folder-dnd] committing note assignment",
                     "notes=", payload.notes.length,
                     "folder=", folderId,
                     "directTarget=", directTarget ? folderList.rowKey(directTarget) : "",
                     "boundary=", boundary ? String(boundary.ownerKey || "") : "")
        if (workspace.currentEditor && typeof checkpointHandler === "function"
                && !checkpointHandler()) {
            console.warn("[folder-dnd] note assignment rejected: editor checkpoint failed")
            return false
        }

        let changed = false
        for (const note of payload.notes) {
            const accepted = workspace.assignNoteFolder(note.storageId, note.noteId, folderId)
            console.info("[folder-dnd] assignment request",
                         "storage=", note.storageId,
                         "note=", note.noteId,
                         "folder=", folderId,
                         "accepted=", accepted)
            if (accepted)
                changed = true
        }
        return changed
    }

    function trashDroppedItems(payload) {
        if (!payload)
            return false
        if (payload.kind === "group") {
            const deleted = workspace.trashFolder(String(payload.groupId || ""))
            if (deleted) {
                selectionController.clear()
                selectedFolderId = ""
                unsortedSelected = false
                editingFolderId = ""
            }
            return deleted
        }
        if (payload.kind !== "notes" || !payload.notes || payload.notes.length === 0)
            return false
        if (typeof outsideNotesDropHandler === "function")
            return Boolean(outsideNotesDropHandler(payload.notes))
        if (workspace.currentEditor && typeof checkpointHandler === "function"
                && !checkpointHandler()) {
            return false
        }

        let changed = false
        for (const note of payload.notes) {
            if (workspace.trashNote(note.storageId, note.noteId))
                changed = true
        }
        return changed
    }

    function createFolder(parentFolderId) {
        const parentId = String(parentFolderId || "")
        if (root.touchActions) {
            openCreateFolderDialog(parentId)
            return
        }
        // Preserve desktop's established create-then-inline-rename flow.
        const created = workspace.createFolder("", parentId)
        if (created.length === 0)
            return
        if (parentId.length > 0)
            workspace.setFolderCollapsed(parentId, false)
        selectedFolderId = created
        unsortedSelected = false
        beginFolderRename(created)
    }

    function openCreateFolderDialog(parentFolderId) {
        if (!workspace.folderCatalogAvailable)
            return
        createFolderDialog.parentFolderId = String(parentFolderId || "")
        createFolderName.text = ""
        createFolderFavorite.checked = false
        createFolderArchived.checked = false
        createFolderDialog.errorText = ""
        createFolderDialog.open()
    }

    function submitFolderCreation() {
        if (!workspace.folderCatalogAvailable)
            return
        const name = createFolderName.text.trim()
        if (name.length === 0)
            return
        const parentId = createFolderDialog.parentFolderId
        const created = workspace.createFolderWithFlags(name, parentId,
                                                        createFolderFavorite.checked,
                                                        createFolderArchived.checked)
        if (created.length === 0) {
            createFolderDialog.errorText = String(workspace.errorString || qsTr("Could not create folder"))
            return
        }
        createFolderDialog.close()
        if (parentId.length > 0)
            workspace.setFolderCollapsed(parentId, false)
        selectedFolderId = created
        unsortedSelected = false
    }

    function focusFolderRename(folderId) {
        renameFocusTimer.folderId = String(folderId)
        renameFocusTimer.attemptsRemaining = 12
        renameFocusTimer.restart()
    }

    function beginFolderRename(folderId) {
        editingFolderId = String(folderId)
        focusFolderRename(editingFolderId)
    }

    function cancelFolderRename(folderId) {
        if (editingFolderId === String(folderId)) {
            renameFocusTimer.stop()
            editingFolderId = ""
        }
    }

    function createNoteInSelectedFolder() {
        if (workspace.currentEditor && typeof checkpointHandler === "function"
                && !checkpointHandler()) {
            return false
        }
        return workspace.createNoteInFolder(selectedFolderId)
    }

    function emptyRecycleBin() {
        if (workspace.currentEditor && typeof checkpointHandler === "function"
                && !checkpointHandler()) {
            return false
        }
        return workspace.emptyRecycleBin()
    }

    function trashContextFolder() {
        const folderId = contextFolderId
        if (!workspace.trashFolder(folderId))
            return false
        selectionController.clear()
        selectedFolderId = ""
        editingFolderId = ""
        unsortedSelected = false
        return true
    }

    function mapMenuPosition(position) {
        return position === undefined ? undefined : folderList.mapToItem(root, position)
    }

    function showFolderMenu(item, position) {
        if (shareTargetMode)
            return
        contextFolderId = String(item.folderId)
        contextFolderTitle = String(item.title)
        contextFolderCollapsed = Boolean(item.groupCollapsed)
        contextFolderFavorite = Boolean(item.favorite)
        contextFolderArchived = Boolean(item.archived)
        contextFolderSystem = Boolean(item.systemFolder)
        contextFolderNoteCount = Number(item.noteCount || 0)
        const mapped = mapMenuPosition(position)
        const menu = contextFolderSystem ? recycleBinContextMenu : folderContextMenu
        if (mapped === undefined)
            menu.popup()
        else if (root.touchActions)
            menu.popupBelowPoint(root, mapped)
        else
            menu.popup(root, mapped)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 6

        Pane {
            visible: !root.shareTargetMode
            Layout.fillWidth: true
            Layout.rightMargin: root.toolbarRightMargin
            Layout.preferredHeight: visible ? toolbarRow.implicitHeight + topPadding + bottomPadding : 0
            padding: 3

            RowLayout {
                id: toolbarRow

                anchors.fill: parent
                spacing: 3

                ToolButton {
                    id: newFolderButton
                    objectName: "newFolderButton"
                    display: AbstractButton.IconOnly
                    enabled: root.workspace.folderCatalogAvailable
                    contentItem: Item {
                        implicitWidth: 32
                        implicitHeight: 32

                        ThemedIcon {
                            anchors.centerIn: parent
                            themeName: "__bundled__"
                            fallbackName: "folder-symbolic.svg"
                            recolorFallback: true
                            fallbackTintMode: "auto"
                            pixelSize: 24
                        }

                        // Explicit create affordance instead of a bare folder.
                        Rectangle {
                            objectName: "newFolderPlusBadge"
                            width: 15
                            height: 15
                            radius: width / 2
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            color: newFolderButton.palette.window
                            border.color: newFolderButton.palette.windowText
                            border.width: 1

                            Label {
                                anchors.centerIn: parent
                                text: "+"
                                font.bold: true
                                font.pixelSize: 14
                                color: newFolderButton.palette.windowText
                            }
                        }
                    }
                    Accessible.name: qsTr("New folder")
                    ToolTip.visible: hovered
                    ToolTip.text: Accessible.name
                    onClicked: root.createFolder("")
                }

                ToolButton {
                    display: AbstractButton.IconOnly
                    enabled: root.workspace.folderCatalogAvailable
                    contentItem: ThemedIcon {
                        themeName: "__bundled__"
                        fallbackName: "go-next-symbolic.svg"
                        recolorFallback: true
                        fallbackTintMode: "auto"
                        pixelSize: 24
                        rotation: -90
                    }
                    Accessible.name: qsTr("Collapse all folders")
                    ToolTip.visible: hovered
                    ToolTip.text: Accessible.name
                    onClicked: root.workspace.collapseAllFolders()
                }

                Item { Layout.fillWidth: true }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            NoteList.NoteCollectionView {
                id: folderList

                anchors.fill: parent
                model: root.workspace.folderNotesModel
                selectionController: root.selectionController
                nativeModelHierarchy: false
                touchActions: root.touchActions
                embeddedEditor: root.embeddedEditor
                shareTargetMode: root.shareTargetMode
                defaultGroupKind: "folder"
                currentStorageId: root.currentStorageId
                currentNoteId: root.currentNoteId
                selectedGroupId: root.selectedFolderId.length > 0
                                 ? root.selectedFolderId
                                 : (root.unsortedSelected ? "unsorted" : "")
                editingGroupId: root.editingFolderId
                viewObjectName: "foldersList"
                previewObjectName: "folderDragPreview"
                previewObjectNamePrefix: "folderDragPreviewItem-"
                renameObjectNamePrefix: "folderRenameField-"
                rowObjectNameProvider: function(item) {
                    return item.groupRow
                            ? "foldersRow-folder-" + item.groupId
                            : "foldersRow-note-" + item.storageId + "-" + item.noteId
                }
                displayTitleProvider: function(item) {
                    return item.groupRow
                            ? qsTr("%1 (%2)").arg(item.title).arg(item.noteCount)
                            : item.title
                }
                groupCanCollapseProvider: function(item) {
                    return item.groupKind === "folder" || item.groupKind === "unsorted"
                            || item.groupKind === "drafts"
                }
                groupToggleHandler: function(item) {
                    if (item.groupKind === "folder")
                        root.workspace.setFolderCollapsed(item.folderId, !item.groupCollapsed)
                    else if (item.groupKind === "unsorted")
                        root.workspace.setUnsortedCollapsed(!item.groupCollapsed)
                    else if (item.groupKind === "drafts")
                        root.workspace.setDraftsCollapsed(!item.groupCollapsed)
                }
                groupActivateHandler: function(item) {
                    if (root.shareTargetMode) {
                        if (item.groupKind === "folder")
                            root.workspace.setFolderCollapsed(item.folderId, !item.groupCollapsed)
                        else if (item.groupKind === "unsorted")
                            root.workspace.setUnsortedCollapsed(!item.groupCollapsed)
                        else if (item.groupKind === "drafts")
                            root.workspace.setDraftsCollapsed(!item.groupCollapsed)
                        return
                    }
                    root.selectedFolderId = item.groupKind === "folder" ? item.folderId : ""
                    root.unsortedSelected = item.groupKind === "unsorted"
                    if (item.groupKind === "folder")
                        root.workspace.setFolderCollapsed(item.folderId, !item.groupCollapsed)
                    else if (item.groupKind === "unsorted")
                        root.workspace.setUnsortedCollapsed(!item.groupCollapsed)
                    else if (item.groupKind === "drafts")
                        root.workspace.setDraftsCollapsed(!item.groupCollapsed)
                }
                noteSelectionHandler: function(item) {
                    // A note selection is independent from a group selection.
                    // Selecting the containing folder here highlights both rows
                    // and makes the toolbar action look as if the folder, not
                    // the note, was selected.
                    root.selectedFolderId = ""
                    root.unsortedSelected = false
                }
                noteActivateHandler: function(item) {
                    root.noteActivated(item.storageId, item.noteId, item.title)
                }
                noteStandaloneHandler: function(item) {
                    root.noteStandaloneRequested(item.storageId, item.noteId)
                }
                noteContextHandler: function(item, position) {
                    const mapped = root.mapMenuPosition(position)
                    root.noteMenuRequested(item.storageId, item.noteId, item.title,
                                           mapped === undefined ? Qt.point(item.width / 2, item.height / 2)
                                                                : mapped,
                                           root.selectionController.descriptor(item))
                }
                groupContextHandler: function(item, position) {
                    if (item.groupKind === "folder")
                        root.showFolderMenu(item, position)
                }
                dragEnabledProvider: function(item) {
                    return !root.shareTargetMode && root.workspace.folderCatalogAvailable
                            && (item.noteRow || (item.groupKind === "folder" && !item.systemFolder))
                }
                dragPayloadProvider: function(item, payload) {
                    if (payload.kind === "group") {
                        payload.groupId = item.folderId
                        payload.sourceDepth = item.itemDepth
                        payload.descendantGroupIds = payload.descendantGroupIds.filter(
                                    function(id) { return String(id).length > 0 && id !== "unsorted" })
                    }
                    return payload
                }
                boundaryProvider: root.dropBoundaries
                directTargetProvider: function() { return null }
                targetUpdateHandler: root.updateDropTarget
                commitHandler: root.commitDrop
                outsideDropHandler: root.trashDroppedItems
                groupRenameHandler: function(item, name) {
                    if (!root.workspace.renameFolder(item.folderId, name))
                        return false
                    root.editingFolderId = ""
                    return true
                }
                groupRenameCancelHandler: function(item) {
                    root.cancelFolderRename(item.folderId)
                }
                diagnosticHandler: function(event, details) {
                    console.info("[folder-dnd]", event, JSON.stringify(details))
                }
            }

            Label {
                anchors.centerIn: parent
                visible: folderList.rowCount() <= 1
                         && root.workspace.noteCount === 0
                         && root.workspace.folderCatalogAvailable
                width: Math.min(parent.width - 32, 360)
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                color: palette.mid
                text: root.shareTargetMode
                      ? qsTr("No notes yet. Create one with the + button.")
                      : qsTr("No notes or folders yet. Create a folder or a note to get started.")
            }

            Label {
                anchors.centerIn: parent
                visible: !root.workspace.folderCatalogAvailable
                width: Math.min(parent.width - 32, 420)
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                color: palette.brightText
                text: qsTr("Folders are unavailable until the encrypted folder catalog is recovered.")
            }
        }
    }

    // On touch screens the keyboard and recycled TreeView delegates make
    // inline creation fragile. A modal dialog collects all initial attributes
    // before committing the folder in one catalog transaction. Existing folder
    // renaming deliberately remains inline (desktop and touch).
    Dialog {
        id: createFolderDialog
        objectName: "createFolderDialog"
        property string parentFolderId: ""
        property string errorText: ""
        readonly property real visibleHeight: {
            if (!parent)
                return 0
            if (typeof nativeKeyboardInsets !== "undefined" && nativeKeyboardInsets !== null)
                return root.keyboardInsets.keyboardTopFromWindow(parent, nativeKeyboardInsets.keyboardTop)
            return root.keyboardInsets.keyboardTop(parent, Qt.inputMethod.keyboardRectangle,
                                                    Qt.inputMethod.visible, Qt.platform.os,
                                                    Screen.devicePixelRatio)
        }

        parent: Overlay.overlay
        modal: true
        focus: true
        title: qsTr("Create folder")
        closePolicy: Popup.CloseOnEscape
        width: Math.min(420, Math.max(260, root.width - 32))
        x: parent ? (parent.width - width) / 2 : 0
        y: parent ? Math.max(12, (visibleHeight - height) / 2) : 0

        onOpened: Qt.callLater(function() { createFolderName.forceActiveFocus() })
        onClosed: {
            createFolderName.focus = false
            if (root.touchActions)
                Qt.inputMethod.hide()
        }

        contentItem: ColumnLayout {
            spacing: 10

            Label {
                text: qsTr("Folder name")
                Layout.fillWidth: true
            }

            TextField {
                id: createFolderName
                objectName: "createFolderName"
                Layout.fillWidth: true
                placeholderText: qsTr("Name")
                selectByMouse: true
                onTextChanged: createFolderDialog.errorText = ""
                onAccepted: root.submitFolderCreation()
            }

            CheckBox {
                id: createFolderFavorite
                objectName: "createFolderFavorite"
                text: qsTr("Add to favorites")
                checked: false
                Layout.fillWidth: true
            }

            CheckBox {
                id: createFolderArchived
                objectName: "createFolderArchived"
                text: qsTr("Hide from menu (Archive)")
                checked: false
                Layout.fillWidth: true
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Archived folders stay available in the folder tree.")
                color: palette.placeholderText
                wrapMode: Text.WordWrap
                visible: createFolderArchived.checked
            }

            Label {
                objectName: "createFolderError"
                Layout.fillWidth: true
                text: createFolderDialog.errorText
                color: palette.text
                wrapMode: Text.WordWrap
                visible: text.length > 0
            }
        }

        footer: RowLayout {
            spacing: 8

            Item { Layout.fillWidth: true }

            Button {
                objectName: "createFolderCancel"
                text: qsTr("Cancel")
                onClicked: createFolderDialog.close()
            }

            Button {
                objectName: "createFolderConfirm"
                text: qsTr("Create")
                highlighted: true
                enabled: createFolderName.text.trim().length > 0
                         && root.workspace.folderCatalogAvailable
                onClicked: root.submitFolderCreation()
            }
        }
    }

    AdaptiveMenu {
        id: folderContextMenu
        objectName: "folderContextMenu"

        modal: true
        dim: false
        focus: true
        onClosed: {
            if (root.pendingContextRenameFolderId.length === 0)
                return
            const folderId = root.pendingContextRenameFolderId
            root.pendingContextRenameFolderId = ""
            root.beginFolderRename(folderId)
        }

        MenuItem {
            text: qsTr("New subfolder")
            onTriggered: root.createFolder(root.contextFolderId)
        }
        MenuItem {
            objectName: "folderContextRenameAction"
            text: qsTr("Rename")
            onTriggered: root.pendingContextRenameFolderId = root.contextFolderId
        }
        MenuItem {
            text: root.contextFolderCollapsed ? qsTr("Expand") : qsTr("Collapse")
            onTriggered: root.workspace.setFolderCollapsed(root.contextFolderId,
                                                            !root.contextFolderCollapsed)
        }
        MenuSeparator { }
        MenuItem {
            text: root.contextFolderFavorite ? qsTr("Remove from favorites") : qsTr("Add to favorites")
            onTriggered: root.workspace.setFolderFlags(root.contextFolderId,
                                                        !root.contextFolderFavorite,
                                                        root.contextFolderArchived)
        }
        MenuItem {
            text: root.contextFolderArchived ? qsTr("Show in menu") : qsTr("Hide from menu")
            onTriggered: root.workspace.setFolderFlags(root.contextFolderId,
                                                        root.contextFolderFavorite,
                                                        !root.contextFolderArchived)
        }
        MenuSeparator { }
        MenuItem {
            text: qsTr("Move to Recycle Bin")
            onTriggered: root.trashContextFolder()
        }
    }

    AdaptiveMenu {
        id: recycleBinContextMenu
        objectName: "recycleBinContextMenu"

        modal: true
        dim: false
        focus: true

        MenuItem {
            objectName: "emptyRecycleBinAction"
            enabled: root.contextFolderNoteCount > 0
            text: qsTr("Empty Recycle Bin")
            onTriggered: emptyRecycleBinDialog.open()
        }
    }

    Dialog {
        id: emptyRecycleBinDialog
        objectName: "emptyRecycleBinDialog"

        parent: root
        x: (root.width - width) / 2
        y: (root.height - height) / 2
        modal: true
        width: Math.min(420, root.width - 32)
        height: Math.min(210, root.height - 32)
        title: qsTr("Empty Recycle Bin")
        standardButtons: Dialog.Yes | Dialog.No

        contentItem: Label {
            id: emptyRecycleBinMessage
            objectName: "emptyRecycleBinMessage"

            wrapMode: Text.WordWrap
            verticalAlignment: Text.AlignTop
            text: qsTr("Permanently delete all notes in the Recycle Bin? This cannot be undone.")
        }

        onAccepted: root.emptyRecycleBin()
    }
}
