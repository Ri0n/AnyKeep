pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import ".." as App
import "../reorder" as Reorder

SwipeDelegate {
    id: row

    required property var collection
    property int rowIndex: -1
    property int itemDepth: 0
    property int itemType: 1
    property int rowKind: itemType
    property string storageId: ""
    property string noteId: ""
    property string title: ""
    property string preview: ""
    property string storageName: ""
    property string iconSource: ""
    property string groupKind: ""
    property string groupId: ""
    property string parentGroupId: ""
    property string folderId: ""
    property string parentFolderId: ""
    property bool groupExpanded: false
    property bool groupHasChildren: false
    property bool groupCollapsed: !groupExpanded
    property bool favorite: false
    property bool archived: false
    property bool systemFolder: false
    property bool pendingDraft: false
    property string draftState: ""
    property string draftError: ""
    property bool loading: false
    property string errorString: ""
    property int noteCount: 0
    property bool internalDragActive: false
    property bool inReusePool: false
    property double suppressClickUntil: 0
    property bool heldNoteDrag: false
    property bool heldNoteMoved: false
    property point heldNoteOrigin: Qt.point(0, 0)

    readonly property bool noteRow: itemType === collection.noteItemType
    readonly property bool openingNote: noteRow
                                        && collection.openingStorageId === storageId
                                        && collection.openingNoteId === noteId
                                        && noteId.length > 0
    readonly property bool groupRow: !noteRow
    readonly property bool compactFlatNoteRow: noteRow && collection.flatNoteRows
    readonly property real leadingInset: compactFlatNoteRow ? 8 : 8 + itemDepth * 18
    readonly property real baseHeight: collection.rowHeight
    readonly property bool noteSelected: !collection.dragSelectionSuppressed
                                         && noteRow
                                         && collection.noteIsSelected(storageId, noteId)
    readonly property bool currentNote: noteRow
                                        && collection.currentStorageId === storageId
                                        && collection.currentNoteId === noteId
    // The current editor and a selected group are distinct states.  A group
    // selection takes visual precedence, otherwise the two full-row
    // highlights look like a stale note selection after a folder is reopened.
    readonly property bool currentNoteHighlighted: currentNote
                                                   && collection.selectedGroupId.length === 0
    readonly property bool selectedGroup: groupRow
                                          && collection.selectedGroupId === groupId
    readonly property bool sourceActive: collection.sourceContains(row)
    readonly property bool directTarget: collection.directTargetContains(row)
    readonly property bool dropBefore: collection.boundaryTargets(row, false)
    readonly property bool dropAfter: collection.boundaryTargets(row, true)
    readonly property bool hierarchyGroupDrop: (dropBefore || dropAfter)
                                                 && collection.activePayload
                                                 && collection.activePayload.kind === "group"
                                                 && collection.groupDropTargetDepth >= 0
    readonly property real hierarchyDropMarkerX: 8
                                                 + Math.max(0, collection.groupDropTargetDepth) * 18
    readonly property bool dragHovered: directTarget || dropBefore || dropAfter
    readonly property bool storageDropHovered: directTarget && groupKind === "storage"
    readonly property bool selectionCheckBoxVisible: collection.selectionMode && noteRow
    readonly property bool mobileNote: collection.touchActions && noteRow
    readonly property bool touchNoteMenuVisible: mobileNote && !collection.shareTargetMode
                                                 && typeof collection.noteContextHandler === "function"
    readonly property bool touchReorderHandleVisible: collection.touchActions
                                                       && groupRow && !editing
                                                       && collection.dragEnabled(row)
    readonly property bool swipeDeleteAvailable: collection.touchActions
                                                  && collection.swipeDeleteEnabled
                                                  && noteRow && !collection.shareTargetMode
    readonly property bool partOfActiveDrag: sourceActive
    // TreeView keeps pooled delegates alive with their last model roles. Only
    // the presented delegate may participate in inline editing; otherwise a
    // hidden duplicate can receive/lose focus and commit the visible editor.
    readonly property bool editing: !inReusePool && visible && groupRow
                                    && collection.editingGroupId === groupId
    readonly property real reorderOffset: displacement.displacement
    readonly property real collapseSpace: displacement.collapseSpace
    readonly property real dropSpace: displacement.beforeSpace
    readonly property real dropAfterSpace: displacement.afterSpace
    readonly property string displayTitle: collection.displayTitle(row)

    objectName: collection.rowObjectName(row)
    width: collection.viewWidth
    implicitHeight: baseHeight
    leftPadding: 0
    rightPadding: collection.rowContentRightPadding
    topPadding: 0
    bottomPadding: 0
    opacity: sourceActive ? 0 : 1
    hoverEnabled: !collection.dragSelectionSuppressed
    highlighted: !collection.dragSelectionSuppressed
                 && (currentNoteHighlighted || selectedGroup)
    transform: Translate { y: row.reorderOffset }

    // A touch scroll keeps the delegate hovered long enough for Controls to
    // show this tooltip.  That turns note excerpts into distracting popups
    // while merely moving through the list; keep hover hints desktop-only.
    ToolTip.visible: !collection.touchActions && !collection.dragSelectionSuppressed && hovered
                     && (draftError.length > 0 || errorString.length > 0 || preview.length > 0)
    ToolTip.text: draftError.length > 0 ? draftError
                  : (errorString.length > 0 ? errorString : preview)

    Component.onCompleted: collection.registerRow(row)
    TableView.onPooled: row.inReusePool = true
    TableView.onReused: row.inReusePool = false
    onGroupIdChanged: scheduleRenameFocusAfterReuse()
    onInReusePoolChanged: {
        if (inReusePool && heldNoteDrag)
            cancelHeldNoteDrag("source-pooled")
        scheduleRenameFocusAfterReuse()
    }

    function scheduleRenameFocusAfterReuse() {
        if (!editing)
            return
        // TreeView can recycle the initially focused rename delegate after the page-level focus retry has already
        // succeeded. Wait until its identity, pool state, and visibility bindings settle before reclaiming focus.
        Qt.callLater(function() {
            if (row.editing && !renameField.activeFocus)
                row.focusRenameField()
        })
    }
    onVisibleChanged: {
        if (!visible && heldNoteDrag)
            cancelHeldNoteDrag("source-hidden")
    }
    onStorageIdChanged: {
        if (heldNoteDrag)
            cancelHeldNoteDrag("source-changed")
    }
    onNoteIdChanged: {
        if (heldNoteDrag)
            cancelHeldNoteDrag("source-changed")
        closeDeleteSwipe()
    }
    onSwipeDeleteAvailableChanged: {
        if (!swipeDeleteAvailable)
            closeDeleteSwipe()
    }
    Component.onDestruction: {
        if (internalDragActive && collection)
            collection.cancelDrag("source-destroyed")
        if (collection)
            collection.unregisterRow(row)
    }

    Reorder.ReorderDisplacement {
        id: displacement

        animationEnabled: Boolean(row.collection)
                          && row.collection.dragging
                          && !row.collection.committingDrop
        sourceActive: row.sourceActive
        targetBefore: row.dropBefore
        targetAfter: row.dropAfter
        naturalExtent: row.baseHeight
        draggedExtent: row.collection ? row.collection.draggedExtent : row.baseHeight
        displacement: row.collection ? row.collection.rowTranslation(row) : 0
    }

    background: Rectangle {
        radius: 4
        color: row.directTarget
               ? Qt.rgba(0.30, 0.76, 0.38, 0.32)
               : row.highlighted
               ? row.palette.highlight
               : row.noteSelected
               ? row.palette.highlight
               : row.hovered
               ? Qt.rgba(row.palette.button.r, row.palette.button.g,
                         row.palette.button.b, 0.45)
               : "transparent"
        border.width: row.directTarget ? 2 : 0
        border.color: Qt.rgba(0.22, 0.68, 0.30, 0.95)

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            y: 0
            height: 3
            visible: row.dropBefore && !row.hierarchyGroupDrop
            color: row.palette.highlight
        }

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            y: parent.height - height
            height: 3
            visible: row.dropAfter && !row.hierarchyGroupDrop
            color: row.palette.highlight
        }

        // Folders resolve their destination depth from horizontal movement.
        // Indenting this marker makes "becomes a child" and "stays a
        // sibling" unambiguous before the drop.  A note move deliberately
        // keeps the familiar full-width marker above.
        Rectangle {
            x: row.hierarchyDropMarkerX
            y: 0
            width: Math.max(0, parent.width - x - 6)
            height: 3
            radius: 1.5
            visible: row.dropBefore && row.hierarchyGroupDrop
            color: row.palette.highlight
        }

        Rectangle {
            x: row.hierarchyDropMarkerX
            y: parent.height - height
            width: Math.max(0, parent.width - x - 6)
            height: 3
            radius: 1.5
            visible: row.dropAfter && row.hierarchyGroupDrop
            color: row.palette.highlight
        }
    }

    contentItem: RowLayout {
        spacing: 8

        Item {
            Layout.preferredWidth: row.leadingInset
            Layout.fillHeight: true
        }

        Item {
            id: touchReorderHandle

            objectName: "noteReorderHandle-" + row.storageId + "-" + row.noteId
            visible: row.touchReorderHandleVisible
            Layout.preferredWidth: visible ? 28 : 0
            Layout.fillHeight: true
            Accessible.role: Accessible.Button
            Accessible.name: row.noteRow ? qsTr("Reorder %1").arg(row.title)
                                          : qsTr("Reorder group %1").arg(row.title)

            Grid {
                anchors.centerIn: parent
                columns: 2
                spacing: 3
                opacity: touchDrag.active ? 1.0 : 0.68

                Repeater {
                    model: 6

                    Rectangle {
                        width: 3
                        height: 3
                        radius: 1.5
                        color: row.highlighted ? row.palette.highlightedText
                                               : row.palette.placeholderText
                    }
                }
            }

            DragHandler {
                id: touchDrag

                target: null
                enabled: touchReorderHandle.visible
                acceptedDevices: PointerDevice.TouchScreen | PointerDevice.Stylus
                onActiveTranslationChanged: {
                    if (active && row.collection)
                        row.collection.moveDrag(row, activeTranslation.x, activeTranslation.y)
                }
                onActiveChanged: {
                    if (!row.collection) {
                        row.internalDragActive = false
                        return
                    }
                    if (active) {
                        row.claimInteractionFocus()
                        const press = touchReorderHandle.mapToItem(
                                        row, centroid.pressPosition.x,
                                        centroid.pressPosition.y)
                        row.collection.beginDrag(row, press.x, press.y)
                    } else if (row.internalDragActive) {
                        row.collection.finishDrag(row)
                    }
                }
            }
        }

        Item {
            Layout.preferredWidth: 20
            Layout.preferredHeight: 20
            Layout.alignment: Qt.AlignVCenter

            Image {
                id: suppliedIcon

                anchors.fill: parent
                visible: !row.openingNote
                source: row.iconSource
                sourceSize.width: 20
                sourceSize.height: 20
                fillMode: Image.PreserveAspectFit
                smooth: true
            }

            App.ThemedIcon {
                anchors.centerIn: parent
                visible: !row.openingNote && suppliedIcon.status !== Image.Ready
                themeName: row.systemFolder ? "__bundled__" : collection.fallbackThemeName(row)
                fallbackName: row.systemFolder ? "user-trash-full-symbolic.svg"
                                              : collection.fallbackIconName(row)
                recolorFallback: true
                fallbackTintMode: String(row.highlighted
                                         ? row.palette.highlightedText
                                         : row.palette.text)
                pixelSize: 20
            }

            BusyIndicator {
                anchors.centerIn: parent
                width: 24
                height: 24
                visible: row.openingNote
                running: visible
                Accessible.name: qsTr("Opening note")
            }

            // Keep the tree control discoverable without reserving a whole
            // extra column before every folder icon.
            ToolButton {
                visible: row.groupRow && collection.groupCanCollapse(row)
                enabled: visible && !row.editing
                width: 13
                height: 13
                anchors.left: parent.left
                anchors.bottom: parent.bottom
                padding: 1
                z: 1
                display: AbstractButton.IconOnly
                Accessible.name: row.groupExpanded
                                 ? qsTr("Collapse %1").arg(row.title)
                                 : qsTr("Expand %1").arg(row.title)
                onClicked: collection.toggleGroup(row)

                contentItem: App.ThemedIcon {
                    themeName: "go-next-symbolic"
                    fallbackName: "go-next-symbolic.svg"
                    recolorFallback: true
                    fallbackTintMode: String(row.highlighted
                                             ? row.palette.highlightedText
                                             : row.palette.text)
                    pixelSize: 11
                    rotation: row.groupExpanded ? 90 : 0
                }
            }
        }

        TextField {
            id: renameField

            objectName: collection.renameObjectName(row)
            Layout.fillWidth: true
            visible: row.editing
            enabled: visible
            text: row.title
            selectByMouse: true
            verticalAlignment: TextInput.AlignVCenter
            onAccepted: row.commitRename()
            onEditingFinished: renameCommitTimer.restart()
            Keys.onEscapePressed: function(event) {
                renameCommitTimer.stop()
                collection.cancelGroupRename(row)
                event.accepted = true
            }
        }

        Timer {
            id: renameCommitTimer

            interval: 50
            onTriggered: {
                // TreeView pooling briefly removes focus from an otherwise active editor. Give a reused delegate time
                // to reclaim it; a real click outside leaves the field unfocused and still commits normally.
                if (row.editing && !renameField.activeFocus)
                    row.commitRename()
            }
        }

        Label {
            // Stable identity lets the QML regression test inspect the
            // *rendered* row, not just the C++ title role.
            objectName: row.noteRow
                        ? "noteTitle-" + row.storageId + "-" + row.noteId
                        : "groupTitle-" + row.groupId
            Layout.fillWidth: true
            visible: !row.editing
            text: row.displayTitle
            font.bold: row.groupRow
            // Android uses Material foreground colors, which follow
            // Material.theme (including dark/light switches).  A generic
            // SwipeDelegate.palette.text can have the wrong contrast against
            // Material's page/background surface.
            color: row.highlighted
                   ? row.palette.highlightedText
                   : (row.archived ? row.palette.placeholderText
                      : (row.collection.touchActions ? row.Material.foreground
                                                     : row.palette.text))
            opacity: row.pendingDraft ? 0.72 : 1.0
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }

        App.ThemedIcon {
            visible: row.favorite
            Layout.preferredWidth: visible ? 18 : 0
            Layout.preferredHeight: 18
            Layout.rightMargin: visible ? 6 : 0
            themeName: "emblem-favorite-symbolic"
            fallbackName: "pin.svg"
            recolorFallback: true
            fallbackTintMode: String(row.highlighted
                                     ? row.palette.highlightedText
                                     : row.palette.text)
            pixelSize: 16
            Accessible.name: row.groupRow ? qsTr("Favorite group") : qsTr("Favorite note")
        }

        CheckBox {
            id: selectionCheckBox
            objectName: "noteSelectionCheckBox-" + row.storageId + "-" + row.noteId
            visible: row.selectionCheckBoxVisible
            checked: collection.noteIsSelected(row.storageId, row.noteId)
            Accessible.name: qsTr("Select %1").arg(row.title)
            onClicked: collection.setNoteSelected(row, checked)
        }

        // A passive tap recognizer never steals a scrolling gesture. The
        // overflow target is a separate hit region, not a row activation.
        Item {
            id: noteMenuButton
            objectName: "noteMenuButton-" + row.storageId + "-" + row.noteId
            visible: row.touchNoteMenuVisible
            enabled: visible && !row.collection.dragging && row.swipe.position === 0
            Layout.preferredWidth: visible ? 44 : 0
            Layout.fillHeight: true
            activeFocusOnTab: enabled
            Accessible.role: Accessible.Button
            Accessible.name: qsTranslate("EditorToolbarImpl", "More actions")
            Accessible.onPressAction: openMenu()

            function openMenu() {
                if (!enabled || row.collection.scrolling)
                    return
                row.claimInteractionFocus()
                row.collection.requestContextMenu(row, mapToItem(row.collection, width / 2, height))
            }

            Rectangle {
                anchors.fill: parent
                anchors.margins: 2
                radius: 4
                color: row.palette.button
                opacity: menuTap.pressed || noteMenuButton.activeFocus ? 0.65 : 0
            }

            App.ThemedIcon {
                anchors.centerIn: parent
                themeName: "view-more-vertical-symbolic"
                fallbackName: "view-more-vertical-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: String(row.highlighted
                                         ? row.palette.highlightedText : row.palette.text)
                pixelSize: 20
            }

            TapHandler {
                id: menuTap
                property bool startedWhileScrolling: false
                acceptedButtons: Qt.LeftButton
                gesturePolicy: TapHandler.DragThreshold
                onPressedChanged: {
                    if (pressed)
                        startedWhileScrolling = row.collection.scrolling
                }
                onTapped: {
                    if (!startedWhileScrolling)
                        noteMenuButton.openMenu()
                }
            }

            Keys.onReturnPressed: openMenu()
            Keys.onSpacePressed: openMenu()
        }
    }

    // Once lifted, the note, rather than the horizontal swipe action, owns
    // the movement until the tracked pointer is released or cancelled.
    swipe.enabled: !row.mobileNote || !row.collection.dragging
    swipe.left: Button {
        objectName: "noteSwipeDelete-" + row.storageId + "-" + row.noteId
        // Qt 6.4 can leave a SwipeDelegate action item painted after a
        // reverse swipe even though the content has returned to its origin.
        // Keep the action instantiated for SwipeDelegate's width calculation,
        // but tie painting and input to the actual swipe position.
        visible: row.swipeDeleteAvailable
        opacity: Math.max(0, Math.min(1, row.swipe.position))
        enabled: opacity > 0.01
        width: row.swipeDeleteAvailable ? Math.max(92, implicitWidth) : 0
        height: row.height
        text: qsTr("Delete")
        onClicked: {
            row.swipe.close()
            collection.deleteNote(row)
        }
    }

    function focusRenameField() {
        if (!row.editing || !renameField.visible || !row.visible)
            return false
        renameCommitTimer.stop()
        renameField.forceActiveFocus()
        renameField.selectAll()
        return renameField.activeFocus
    }

    function openDeleteSwipe() {
        if (swipeDeleteAvailable)
            swipe.open(SwipeDelegate.Left)
    }

    function closeDeleteSwipe() {
        swipe.close()
    }

    function claimInteractionFocus() {
        // Pointer navigation is disabled on the owning TreeView because row
        // selection is handled explicitly. Mirror the missing focus transfer
        // so clicks still finish inline editors and leave search fields.
        if (!row.editing)
            row.forceActiveFocus(Qt.MouseFocusReason)
    }

    function commitRename() {
        // Model roles and bindings are updated in separate steps when a
        // TreeView delegate is reused. Never commit an editing value carried
        // over from its previous row identity.
        if (!editing || String(groupId) !== String(collection.editingGroupId))
            return
        const name = renameField.text.trim()
        if (name.length === 0) {
            focusRenameField()
            return
        }
        if (!collection.commitGroupRename(row, name))
            focusRenameField()
    }

    DragHandler {
        id: rowDrag

        target: null
        cursorShape: row.internalDragActive && row.collection
                     && row.collection.pointerOutsideWindow()
                     ? Qt.ForbiddenCursor : Qt.ClosedHandCursor
        enabled: Boolean(row.collection)
                 && typeof row.collection.dragEnabled === "function"
                 && row.collection.dragEnabled(row) && !row.editing && !row.mobileNote
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        onActiveTranslationChanged: {
            if (active && row.collection)
                row.collection.moveDrag(row, activeTranslation.x, activeTranslation.y)
        }
        onActiveChanged: {
            if (!row.collection) {
                row.internalDragActive = false
                return
            }
            if (active) {
                row.claimInteractionFocus()
                // pressPosition is in this delegate's local coordinates.
                // Do not reconstruct it from activeTranslation: TreeView can
                // scroll between the press and its drag threshold, making the
                // two values refer to different coordinate spaces.
                row.collection.beginDrag(row,
                                         centroid.pressPosition.x,
                                         centroid.pressPosition.y)
            }
            else if (row.internalDragActive)
                row.collection.finishDrag(row)
        }
    }

    TapHandler {
        id: desktopSelectionHandler

        acceptedButtons: Qt.LeftButton
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        enabled: Boolean(row.collection) && row.noteRow
                 && !row.collection.touchActions && !row.collection.shareTargetMode
                 && !row.collection.dragSelectionSuppressed && !row.editing
        gesturePolicy: TapHandler.DragThreshold
        onTapped: function(eventPoint, button) {
            row.claimInteractionFocus()
            row.suppressClickUntil = Date.now() + 100
            collection.selectDesktopNote(row, desktopSelectionHandler.point.modifiers)
        }
    }

    TapHandler {
        acceptedButtons: Qt.LeftButton
        acceptedDevices: PointerDevice.Mouse
        enabled: Boolean(row.collection) && row.noteRow
                 && !row.mobileNote
                 && row.collection.embeddedEditor && !row.collection.shareTargetMode
                 && !row.collection.dragSelectionSuppressed
        onDoubleTapped: collection.openStandalone(row)
    }

    onClicked: {
        if (mobileNote)
            return
        if (collection.dragSelectionSuppressed || Date.now() < suppressClickUntil) {
            suppressClickUntil = 0
            return
        }
        row.claimInteractionFocus()
        if (row.groupRow)
            collection.activateGroup(row)
    }

    // Mobile notes use the same gesture recognizer for tap and hold, rather
    // than the SwipeDelegate's synthesized mouse click after a touch.
    Accessible.onPressAction: {
        if (mobileNote)
            activateTouchNote()
        else
            row.clicked()
    }
    Keys.onPressed: function(event) {
        if (mobileNote && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                           || event.key === Qt.Key_Space)) {
            activateTouchNote()
            event.accepted = true
        } else {
            event.accepted = false
        }
    }

    function activateTouchNote() {
        if (!collection.dragging && !inReusePool) {
            row.claimInteractionFocus()
            collection.activateNote(row)
        }
    }

    function isNoteBodyPress(position) {
        if (row.swipe.position !== 0 || collection.scrolling || collection.dragging)
            return false
        for (const control of [noteMenuButton, selectionCheckBox]) {
            if (control.visible && control.contains(control.mapFromItem(row, position)))
                return false
        }
        return true
    }

    function beginHeldNoteDrag(position) {
        if (!notePointer.active || notePointer.point.id !== noteTap.point.id
                || !collection.dragEnabled(row) || collection.scrolling)
            return
        row.claimInteractionFocus()
        heldNoteOrigin = position
        heldNoteMoved = false
        const local = row.mapFromItem(null, position)
        heldNoteDrag = collection.beginDrag(row, local.x, local.y)
        if (heldNoteDrag && typeof mobileApp !== "undefined"
                && typeof mobileApp.performLongPressHaptic === "function")
            mobileApp.performLongPressHaptic()
    }

    function moveHeldNoteDrag(position) {
        if (!heldNoteDrag || !internalDragActive)
            return
        const dx = position.x - heldNoteOrigin.x
        const dy = position.y - heldNoteOrigin.y
        if (Math.sqrt(dx * dx + dy * dy) >= noteTap.dragThreshold)
            heldNoteMoved = true
        collection.moveDrag(row, dx, dy)
    }

    function cancelHeldNoteDrag(reason) {
        heldNoteDrag = false
        if (internalDragActive)
            collection.cancelDrag(reason)
    }

    // Track the original pointer passively from press to release. Before the
    // system hold threshold, the TreeView and SwipeDelegate remain free to
    // scroll/swipe. Only a valid long press starts the existing reorder
    // controller, which then owns the preview and drop routing.
    PointHandler {
        id: notePointer
        enabled: row.mobileNote && !row.inReusePool
        acceptedButtons: Qt.NoButton
        target: null
        onEnabledChanged: {
            if (!enabled && row.heldNoteDrag)
                row.cancelHeldNoteDrag("touch-disabled")
        }
        onPointChanged: {
            if (active)
                row.moveHeldNoteDrag(point.scenePosition)
        }
        onGrabChanged: function(transition, eventPoint) {
            if (!row.heldNoteDrag)
                return
            if (transition === PointerDevice.CancelGrabPassive) {
                row.cancelHeldNoteDrag("touch-cancelled")
            } else if (transition === PointerDevice.UngrabPassive) {
                row.moveHeldNoteDrag(eventPoint.scenePosition)
                row.heldNoteDrag = false
                if (row.internalDragActive) {
                    if (row.heldNoteMoved)
                        row.collection.finishDrag(row)
                    else
                        row.collection.cancelDrag("hold-without-movement")
                }
            }
        }
    }

    TapHandler {
        id: noteTap
        enabled: row.mobileNote && !row.inReusePool
        property bool bodyPress: false
        acceptedButtons: Qt.LeftButton
        gesturePolicy: TapHandler.DragThreshold
        onPressedChanged: {
            if (pressed)
                bodyPress = row.isNoteBodyPress(point.pressPosition)
        }
        onTapped: {
            if (bodyPress && !row.collection.scrolling)
                row.activateTouchNote()
        }
        onLongPressed: {
            if (bodyPress)
                row.beginHeldNoteDrag(point.scenePosition)
        }
    }

    MouseArea {
        id: contextArea

        anchors.fill: parent
        acceptedButtons: Qt.RightButton
        preventStealing: true
        onClicked: function(mouse) {
            row.claimInteractionFocus()
            collection.requestContextMenu(
                        row, contextArea.mapToItem(collection,
                                                   Qt.point(mouse.x, mouse.y)))
        }
    }

    TapHandler {
        id: touchHold
        enabled: collection.touchActions && row.groupRow && !collection.shareTargetMode
        acceptedButtons: Qt.LeftButton
        acceptedDevices: PointerDevice.TouchScreen | PointerDevice.Stylus
        gesturePolicy: TapHandler.DragThreshold
        onLongPressed: {
            row.claimInteractionFocus()
            row.suppressClickUntil = Date.now() + 1000
            collection.requestContextMenu(row, row.mapToItem(collection, touchHold.point.position))
        }
    }
}
