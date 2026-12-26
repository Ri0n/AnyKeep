import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../support/ListBlockBehavior.js" as ListBlockBehavior
import "../../reorder" as Reorder

Column {
    id: listRoot

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    LayoutMirroring.enabled: rightToLeft
    LayoutMirroring.childrenInherit: true

    required property var editorView
    required property var block
    required property var reorderController
    required property Component editorDelegate

    property var itemData: block.items
    property var checkedData: block.checkedItems
    property var indentData: block.itemIndents
    property var typeData: block.itemTypes
    property bool syncingItems: false
    property var pendingItemSplice: null
    property var pendingItemMove: null
    property int blockIndex: block.index
    property int itemsRevision: 0
    property int handleHoverLevel: -1
    property int handleHoverItem: -1
    readonly property int itemSpacing: Math.max(5, Math.round(editorView.editorFontMetricsHeight * 0.3))
    readonly property real collapsedTailSpacing: {
        const first = reorderController.sourceItem
        if (first <= 0 || !isSourceIndex(listModel.count - 1))
            return 0
        const row = rowAt(first)
        // Removing the tail makes the item above it the last row. Close
        // its trailing spacing in step with the dragged rows' collapse.
        return row && row.naturalHeight > 0
                ? itemSpacing * Math.min(1, row.collapseSpace / row.naturalHeight) : 0
    }
    readonly property int focusedItem: editorView.activeEditor
                                       && editorView.activeEditor.blockIndex === blockIndex
                                       && editorView.activeEditor.listItemIndex >= 0
                                       ? editorView.activeEditor.listItemIndex : -1
    readonly property int handleAnchorItem: handleHoverItem >= 0 ? handleHoverItem
                                          : (editorView.touchMode ? focusedItem : -1)
    readonly property int activeLevel: handleHoverLevel >= 0 ? handleHoverLevel
                                  : (handleAnchorItem >= 0 ? itemIndent(handleAnchorItem) : -1)
    readonly property var activeLevelRange: {
        itemsRevision
        return levelRangeForItem(handleAnchorItem)
    }
    readonly property bool showFocusedLevelHandle: editorView.touchMode && activeLevelRange.start >= 0
    readonly property int levelHandleGutter: editorView.listLevelHandleGutter

    width: block.width

    onItemDataChanged: syncItems(reorderController.committingDrop)
    onCheckedDataChanged: syncItems()
    onIndentDataChanged: syncItems()
    onTypeDataChanged: syncItems()
    Component.onCompleted: {
        syncItems()
        reorderController.registerListBlock(listRoot)
    }
    Component.onDestruction: reorderController.unregisterListBlock(listRoot)

    function syncItems(forceEditorText) {
        syncingItems = true
        const move = pendingItemMove
        if (move) {
            pendingItemMove = null
            listModel.move(move.first, move.to, move.count)
        }
        const values = itemData || []
        const resized = listModel.count !== values.length
        if (resized) {
            // Resize at the changed range, keeping the editors on both sides.
            // Trimming the tail and rewriting shifted rows loses their focus,
            // QTextDocument state and any in-progress swipe displacement.
            let first = 0
            let removed = 0
            let inserted = 0
            const splice = pendingItemSplice
            if (splice && listModel.count - splice.removed + splice.inserted === values.length) {
                // Equal/empty items cannot identify the edited range by text.
                first = splice.first
                removed = splice.removed
                inserted = splice.inserted
            } else {
                while (first < listModel.count && first < values.length
                       && listModel.get(first).itemText === values[first])
                    ++first
                let suffix = 0
                while (suffix < listModel.count - first && suffix < values.length - first
                       && listModel.get(listModel.count - 1 - suffix).itemText
                          === values[values.length - 1 - suffix])
                    ++suffix
                removed = listModel.count - first - suffix
                inserted = values.length - first - suffix
            }
            const shared = Math.min(removed, inserted)
            if (removed > inserted)
                listModel.remove(first + shared, removed - inserted)
            for (let index = shared; index < inserted; ++index)
                listModel.insert(first + index,
                                 { itemText: "", itemChecked: false, itemIndent: 0, itemType: 2 })
        }
        for (let index = 0; index < values.length; ++index) {
            if (listModel.get(index).itemText !== values[index])
                listModel.setProperty(index, "itemText", values[index])
            const checked = Boolean(checkedData[index])
            if (listModel.get(index).itemChecked !== checked)
                listModel.setProperty(index, "itemChecked", checked)
            const indent = Number(indentData[index] || 0)
            if (listModel.get(index).itemIndent !== indent)
                listModel.setProperty(index, "itemIndent", indent)
            const type = Number(typeData[index] === undefined ? block.blockType : typeData[index])
            if (listModel.get(index).itemType !== type)
                listModel.setProperty(index, "itemType", type)
        }
        // A focused editor normally defers source updates. Reordering changes which item
        // its row represents, so keeping the old text would display a duplicate until blur.
        if (forceEditorText) {
            for (let index = 0; index < listModel.count; ++index) {
                const row = rowAt(index)
                const cell = row ? row.listEditor : null
                if (cell && typeof cell.applySourceText === "function")
                    cell.applySourceText(true)
            }
        }
        syncingItems = false
        ++itemsRevision
        // Repeater creates rows synchronously, but Column positions them on
        // polish. Finish that layout before the command transfers focus: the
        // new editor's initial y=0 would otherwise reveal the list's beginning.
        if (resized || move)
            forceLayout()
    }

    // Carry the known range only while the canonical model publishes its
    // roles. This is a projection hint, not a second list mutation or storage.
    function insertItem(index, text) {
        pendingItemSplice = { first: index, removed: 0, inserted: 1 }
        try {
            editorView.blockModel.insertListItem(blockIndex, index, text)
        } finally {
            pendingItemSplice = null
        }
    }

    function removeItems(first, last) {
        if (first === 0 && last + 1 === itemCount()) {
            // Converting the whole list to a paragraph destroys this component.
            editorView.blockModel.removeListItems(blockIndex, first, last)
            return
        }
        pendingItemSplice = { first: first, removed: last - first + 1, inserted: 0 }
        try {
            editorView.blockModel.removeListItems(blockIndex, first, last)
        } finally {
            pendingItemSplice = null
        }
    }

    function moveItems(first, end, target, to, indent, selectedItemsOnly) {
        const count = end - first
        const sameList = target === listRoot
        const removesList = !sameList && count === itemCount()
        if (sameList) {
            if (first !== to)
                pendingItemMove = { first: first, to: to, count: count }
        } else {
            if (!removesList)
                pendingItemSplice = { first: first, removed: count, inserted: 0 }
            target.pendingItemSplice = { first: to, removed: 0, inserted: count }
        }
        try {
            const row = editorView.blockModel.moveListRangeResolved(
                        blockIndex, first, end - 1, target.blockIndex, to, indent, selectedItemsOnly)
            if (row >= 0 && pendingItemMove)
                syncItems(true)
            return row
        } finally {
            if (!removesList) {
                pendingItemMove = null
                pendingItemSplice = null
            }
            if (!sameList && target)
                target.pendingItemSplice = null
        }
    }

    function rowAt(index) {
        return listRepeater.itemAt(index)
    }

    function itemCount() {
        return listModel.count
    }

    function itemIndent(index) {
        const item = index >= 0 && index < listModel.count ? listModel.get(index) : null
        return item ? Number(item.itemIndent) : 0
    }

    function rangeIndent(first, end) {
        let indent = itemIndent(first)
        for (let item = first + 1; item < end; ++item)
            indent = Math.min(indent, itemIndent(item))
        return indent
    }

    function itemText(index) {
        return listModel.get(index).itemText
    }

    function itemNumber(index) {
        const current = listModel.get(index)
        if (!current)
            return 1
        const level = current.itemIndent
        let number = 1
        for (let previous = index - 1; previous >= 0; --previous) {
            const item = listModel.get(previous)
            if (item.itemIndent < level)
                break
            if (item.itemIndent === level && item.itemType === 5)
                ++number
        }
        return number
    }

    function subtreeEnd(index) {
        return hierarchyRange.subtreeEnd(index)
    }

    function levelRangeForItem(index) {
        return hierarchyRange.levelRange(index)
    }

    function markerCenterXForIndent(indent) {
        const markerX = Math.max(0, Number(indent)) * editorView.listIndent
                        + editorView.listMarkerWidth / 2
        return listRoot.mapToItem(editorView.contentItem,
                                  rightToLeft ? width - markerX : markerX, 0).x
    }

    function levelHandleHeight(range) {
        if (!range || range.start < 0)
            return 0
        const first = rowAt(range.start)
        const last = rowAt(range.end - 1)
        return first && last ? Math.max(0, last.y + last.naturalHeight - first.y) : 0
    }

    function isSourceIndex(index) {
        return reorderController.dragging
                && reorderController.sourceBlock === listRoot
                // A complete list is already collapsed by its document block
                // delegate. Collapsing its rows as well would remove the same
                // height twice and pull every following block above the source.
                && !reorderController.wholeListBlockDrag
                && index >= reorderController.sourceItem
                && index < reorderController.sourceEnd
    }

    function remainingItemCount() {
        return listModel.count - (reorderController.sourceBlock === listRoot
                                  ? reorderController.sourceEnd - reorderController.sourceItem : 0)
    }

    function originalIndexForRemaining(index) {
        if (reorderController.sourceBlock !== listRoot || index < reorderController.sourceItem)
            return index
        return index + reorderController.sourceEnd - reorderController.sourceItem
    }

    function remainingIndexForOriginal(index) {
        if (reorderController.sourceBlock !== listRoot || index < reorderController.sourceItem)
            return index
        if (index >= reorderController.sourceEnd)
            return index - (reorderController.sourceEnd - reorderController.sourceItem)
        return -1
    }

    function remainingIndentAt(index) {
        const projected = reorderController.remainingSourceIndents
        if (reorderController.sourceBlock === listRoot && projected)
            return Number(projected[index] || 0)
        const original = originalIndexForRemaining(index)
        return original >= 0 && original < listModel.count
                ? Number(listModel.get(original).itemIndent) : 0
    }

    function naturalBoundaryOffset(index) {
        const count = remainingItemCount()
        const boundary = Math.max(0, Math.min(Number(index), count))
        let offset = 0
        for (let remaining = 0; remaining < boundary; ++remaining) {
            const row = rowAt(originalIndexForRemaining(remaining))
            if (row)
                offset += Number(row.naturalHeight)
        }
        return offset
    }

    function animatedRowDisplacement(row) {
        if (!row)
            return 0
        const sourceDisplacement = row.sourceRow
                ? Math.max(0, row.naturalHeight - row.collapseSpace) : 0
        return sourceDisplacement + row.dropSpace - row.collapsedTrailingSpace
    }

    function animatedLayoutDisplacement() {
        // Whole-list insertion is rendered with row/block transforms. Letting
        // dropSpace also enlarge the Column would duplicate the dragged extent
        // in ListView.contentHeight and send virtualized blocks far downward.
        if (reorderController.wholeListBlockDrag)
            return 0
        let displacement = endDropSpacer.dropSpace
        for (let index = 0; index < listModel.count; ++index)
            displacement += animatedRowDisplacement(rowAt(index))
        return displacement
    }

    function animatedDisplacementBeforeBoundary(index) {
        const count = remainingItemCount()
        if (count === 0)
            return 0
        const boundaryOriginal = index < count
                ? originalIndexForRemaining(index)
                : originalIndexForRemaining(count - 1)
        let displacement = 0
        for (let original = 0; original < boundaryOriginal; ++original)
            displacement += animatedRowDisplacement(rowAt(original))
        return displacement
    }

    function structuralDropOffsetForRow(originalIndex) {
        if (!reorderController.wholeListBlockDrag)
            return 0
        // Sum the animated spacers rather than switching a fixed translation
        // at targetItem. When the target advances, the old spacer closes while
        // the new one opens, so every affected row keeps a continuous path.
        // Keep consuming a closing spacer after the pointer leaves this list:
        // it cancels the destination block's reverse translation and prevents
        // untouched list rows from moving with the preceding block.
        let offset = 0
        for (let index = 0; index <= originalIndex; ++index) {
            const row = rowAt(index)
            if (row)
                offset += Number(row.dropSpace)
        }
        return offset
    }

    function boundaryDescriptor(index) {
        const count = remainingItemCount()
        if (count === 0)
            return { owner: listRoot, afterOwner: false }
        if (index < count) {
            const row = rowAt(originalIndexForRemaining(index))
            return { owner: row || listRoot, afterOwner: false }
        }
        const lastRow = rowAt(originalIndexForRemaining(count - 1))
        return { owner: lastRow || listRoot, afterOwner: Boolean(lastRow) }
    }

    function focusItem(itemIndex, position, preserveViewport, viewportY) {
        editorView.focusEditorAddress({
            blockIndex: block.index,
            listItemIndex: itemIndex,
            tableCellIndex: -1,
            field: "listItem",
            cursorPosition: position,
            preserveViewport: Boolean(preserveViewport),
            viewportY: viewportY
        })
    }

    function focusItemVertically(itemIndex, x, atBottom) {
        Qt.callLater(function() {
            const row = rowAt(itemIndex)
            const cell = row ? row.listEditor : null
            if (!cell)
                return
            cell.forceActiveFocus()
            const y = atBottom ? Math.max(0, cell.height - cell.bottomPadding - 1)
                               : cell.topPadding + 1
            cell.cursorPosition = cell.positionAt(x, y)
            editorView.activeEditor = cell
        })
    }

    function selectedItemRange() {
        let first = -1
        let last = -1
        for (let index = 0; index < listModel.count; ++index) {
            const row = rowAt(index)
            if (row && row.listEditor
                    && row.listEditor.selectionStart !== row.listEditor.selectionEnd) {
                if (first < 0)
                    first = index
                last = index
            }
        }
        return { first: first, last: last }
    }

    function handleItemKey(event, cell, itemIndex) {
        return ListBlockBehavior.handleKey(listRoot, editorView, event, cell, itemIndex)
    }

    ListModel {
        id: listModel
    }

    Reorder.HierarchyRange {
        id: hierarchyRange

        countProvider: function() { return listRoot.itemCount() }
        depthProvider: function(index) { return listRoot.itemIndent(index) }
    }

    Repeater {
        id: listRepeater
        model: listModel

        Item {
            id: rowWrapper

            required property int index
            required property string itemText
            required property bool itemChecked
            required property int itemIndent
            required property int itemType

            property alias listEditor: editorLoader.item
            property alias markerItem: markerSlot
            property alias dragContent: rowContent
            property real swipeOffset: 0
            // Test the finger's position against the far edge of the list,
            // not how far the row has translated. Translation-based thresholds
            // depend on where the user first grabbed the item.
            property real swipePointerX: -1
            readonly property real deleteEdgeMargin: Math.max(24, 8 * editorView.editorFontAverageCharacterWidth)
            readonly property bool inDeleteZone: swipePointerX >= 0
                && (listRoot.rightToLeft ? swipeOffset < -24 : swipeOffset > 24)
                && (listRoot.rightToLeft ? swipePointerX <= deleteEdgeMargin
                                        : swipePointerX >= listRoot.width - deleteEdgeMargin)
            readonly property bool sourceRow: listRoot.isSourceIndex(index)
            readonly property var ownLevelRange: {
                listRoot.itemsRevision
                return listRoot.levelRangeForItem(index)
            }
            readonly property bool startsLevelRange: ownLevelRange.start === index
            readonly property bool ownsLevelHandle: listRoot.showFocusedLevelHandle
                                                   && index === listRoot.activeLevelRange.start
            readonly property int remainingIndex: listRoot.remainingIndexForOriginal(index)
            readonly property bool dropBefore: !sourceRow
                                                   && reorderController.targetBlock === listRoot
                                                   && reorderController.targetItem === remainingIndex
            readonly property alias collapseSpace: rowDisplacement.collapseSpace
            readonly property alias dropSpace: rowDisplacement.beforeSpace
            readonly property real structuralDropOffset:
                listRoot.structuralDropOffsetForRow(index)
            readonly property real trailingSpace: index + 1 < listModel.count ? listRoot.itemSpacing : 0
            readonly property real collapsedTrailingSpace: index + 1 === reorderController.sourceItem
                                                           ? listRoot.collapsedTailSpacing : 0
            readonly property real naturalHeight: rowContent.implicitHeight + trailingSpace

            objectName: "listRow-" + listRoot.blockIndex + "-" + index
            width: listRoot.width
            height: reorderController.wholeListBlockDrag
                    ? naturalHeight : rowDisplacement.layoutExtent - collapsedTrailingSpace
            z: ownsLevelHandle || (!editorView.touchMode && startsLevelRange) ? 20 : 0

            transform: Translate {
                y: rowWrapper.structuralDropOffset
            }

            Reorder.ReorderDisplacement {
                id: rowDisplacement

                animationEnabled: reorderController.dragging && !reorderController.committingDrop
                sourceActive: rowWrapper.sourceRow
                targetBefore: rowWrapper.dropBefore
                naturalExtent: rowWrapper.naturalHeight
                draggedExtent: reorderController.listDraggedHeight
            }

            function removeBySwipe() {
                // The mutation destroys this row. Capture the surviving owners
                // before it runs so focus restoration does not use a dead context.
                const controller = listRoot.editorView
                const list = listRoot
                const row = listRoot.blockIndex
                const firstItem = index
                const endItem = list.subtreeEnd(firstItem)
                controller.runEditTransaction("delete-list-items", function() {
                    controller.prepareForStructuralMutation()
                    list.removeItems(firstItem, endItem - 1)
                    controller.focusAfterListItemsRemoved(row, firstItem)
                })
            }

            Rectangle {
                anchors.fill: parent
                visible: editorView.touchMode && rowWrapper.inDeleteZone
                color: "#b3261e"

                Label {
                    anchors.left: rowWrapper.swipeOffset > 0 ? parent.left : undefined
                    anchors.right: rowWrapper.swipeOffset < 0 ? parent.right : undefined
                    anchors.leftMargin: 16
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Delete")
                    color: "white"
                    font.bold: true
                }
            }

            RowLayout {
                id: rowContent

                x: (listRoot.rightToLeft ? 0 : rowWrapper.itemIndent * editorView.listIndent)
                   + rowWrapper.swipeOffset
                y: reorderController.wholeListBlockDrag ? 0 : rowWrapper.dropSpace
                width: Math.max(0, listRoot.width
                                  - rowWrapper.itemIndent * editorView.listIndent)
                height: implicitHeight
                spacing: 0

                Item {
                    id: markerSlot

                    objectName: "listMarker-" + listRoot.blockIndex + "-" + rowWrapper.index
                    readonly property real indicatorCenterX: taskMarker.indicator
                                                                    ? taskMarker.indicator.x
                                                                      + taskMarker.indicator.width / 2
                                                                    : width / 2
                    Layout.preferredWidth: editorView.listMarkerWidth
                    Layout.minimumWidth: editorView.listMarkerWidth
                    Layout.preferredHeight: editorView.touchMode ? 44 : editorView.editorFontMetricsHeight
                    Layout.alignment: Qt.AlignTop

                    function toggleTask() {
                        if (rowWrapper.itemType === 2) {
                            editorView.runEditTransaction("toggle-task", function() {
                                editorView.blockModel.setChecked(
                                    listRoot.blockIndex, rowWrapper.index, !rowWrapper.itemChecked)
                            })
                        }
                    }

                    CheckBox {
                        id: taskMarker

                        objectName: "taskMarker-" + listRoot.blockIndex + "-" + rowWrapper.index
                        visible: rowWrapper.itemType === 2
                        checked: rowWrapper.itemChecked
                        anchors.top: parent.top
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: parent.width
                        // Material indicators are centered within the CheckBox.
                        // On touch, a font-height control placed them above the
                        // first text line; match the row's touch target instead.
                        height: editorView.touchMode ? 44 : editorView.editorFontMetricsHeight
                        padding: 0
                        // On touch the passive grip recognizer owns pointer
                        // taps as well as holds. A native CheckBox click must
                        // not toggle the model a second time.
                        nextCheckState: function() {
                            return editorView.touchMode ? checkState
                                                        : (checked ? Qt.Unchecked : Qt.Checked)
                        }
                        onClicked: {
                            if (!editorView.touchMode) {
                                editorView.runEditTransaction("toggle-task", function() {
                                    editorView.blockModel.setChecked(listRoot.blockIndex, rowWrapper.index, checked)
                                })
                            }
                        }
                        Accessible.onPressAction: markerSlot.toggleTask()
                        Keys.onSpacePressed: markerSlot.toggleTask()
                    }

                    Label {
                        objectName: "listGlyph-" + listRoot.blockIndex + "-" + rowWrapper.index
                        visible: rowWrapper.itemType !== 2
                        text: rowWrapper.itemType === 5
                              ? listRoot.itemNumber(rowWrapper.index) + "." : "●"
                        anchors.verticalCenter: parent.verticalCenter
                        x: Math.round(markerSlot.indicatorCenterX - width / 2)
                        width: implicitWidth
                        height: editorView.editorFontMetricsHeight
                        font.family: editorView.editorFont.family
                        font.pointSize: rowWrapper.itemType === 1
                                        ? editorView.editorPointSize * 0.72
                                        : editorView.editorPointSize
                        verticalAlignment: Text.AlignVCenter
                    }

                    Reorder.ReorderDragHandle {
                        objectName: "listReorderHandle-" + listRoot.blockIndex + "-" + rowWrapper.index
                        anchors.fill: parent
                        holdBeforeTouchDrag: editorView.touchMode
                        touchScrollItem: editorView
                        dragEnabled: dragging || (!reorderController.dragging
                                     && !editorView.blockInReorderRange(listRoot.blockIndex)
                                     && !editorView.listHasReorderSelection(listRoot.blockIndex))
                        hoverCursorShape: rowWrapper.itemType === 2 ? Qt.PointingHandCursor : Qt.OpenHandCursor
                        onDragStarted: reorderController.startListDrag(listRoot, rowWrapper)
                        onDragMoved: function(dx, dy) { reorderController.moveListDrag(dx, dy) }
                        onDragFinished: reorderController.finishListDrag()
                        onDragCanceled: reorderController.cancelDrag()
                        onTapped: markerSlot.toggleTask()
                    }
                }

                Loader {
                    id: editorLoader

                    property var listRow: rowWrapper
                    property var listBlock: listRoot
                    sourceComponent: listRoot.editorDelegate
                    readonly property real firstLineTopMargin: {
                        if (!item)
                            return 0
                        // Re-evaluate after text layout or padding changes.
                        item.contentHeight
                        item.topPadding
                        const line = item.positionToRectangle(0)
                        return Math.max(0, (markerSlot.Layout.preferredHeight - line.height) / 2 - line.y)
                    }
                    Layout.fillWidth: true
                    // Center the first line beside the marker, not the entire
                    // editor. IME Return temporarily adds a paragraph; vertical
                    // centering would move the existing text up and back down.
                    Layout.alignment: Qt.AlignTop
                    Layout.topMargin: firstLineTopMargin
                    Layout.preferredHeight: item ? item.implicitHeight : 0
                }
            }

            DragHandler {
                id: swipeHandler

                parent: editorLoader
                enabled: editorView.touchMode && !reorderController.dragging
                target: null
                acceptedDevices: PointerDevice.TouchScreen
                xAxis.enabled: true
                yAxis.enabled: false

                onActiveTranslationChanged: {
                    rowWrapper.swipeOffset = activeTranslation.x
                    // Scene coordinates are independent of the rowContent
                    // translation that follows the gesture.
                    const point = listRoot.mapFromItem(null, centroid.scenePosition.x,
                                                       centroid.scenePosition.y)
                    rowWrapper.swipePointerX = point.x
                }
                onActiveChanged: {
                    if (active)
                        return
                    const deleteItem = rowWrapper.inDeleteZone
                    rowWrapper.swipePointerX = -1
                    if (deleteItem)
                        rowWrapper.removeBySwipe()
                    else
                        rowWrapper.swipeOffset = 0
                }
                onCanceled: {
                    rowWrapper.swipePointerX = -1
                    rowWrapper.swipeOffset = 0
                }
            }

            Behavior on swipeOffset {
                enabled: !swipeHandler.active

                NumberAnimation {
                    duration: 160
                    easing.type: Easing.OutCubic
                }
            }

            Reorder.BlockReorderHandle {
                id: levelHandle

                property real dragHeightSnapshot: 0
                readonly property var handleRange: editorView.touchMode ? listRoot.activeLevelRange
                                                                         : rowWrapper.ownLevelRange
                readonly property int handleLevel: editorView.touchMode ? listRoot.activeLevel
                                                                        : rowWrapper.itemIndent
                readonly property bool active: editorView.touchMode ? rowWrapper.ownsLevelHandle
                                                                    : rowWrapper.startsLevelRange

                objectName: "listLevelReorderHandle-" + listRoot.blockIndex + "-"
                            + handleLevel + "-" + rowWrapper.index
                visible: dragging || (active && !reorderController.dragging
                                      && !editorView.blockInReorderRange(listRoot.blockIndex)
                                      && !editorView.listHasReorderSelection(listRoot.blockIndex))
                forceVisible: editorView.touchMode
                holdBeforeTouchDrag: editorView.touchMode
                touchScrollItem: editorView
                fullHeight: true
                x: listRoot.rightToLeft
                   ? rowWrapper.width - handleLevel * editorView.listIndent - levelHandleGutter
                   : handleLevel * editorView.listIndent - levelHandleGutter
                y: 0
                width: Math.max(12, levelHandleGutter - 2)
                height: dragging && dragHeightSnapshot > 0
                        ? dragHeightSnapshot : listRoot.levelHandleHeight(handleRange)
                z: 10
                dragEnabled: !reorderController.dragging || dragging

                onHoveredChanged: {
                    if (hovered) {
                        listRoot.handleHoverLevel = levelHandle.handleLevel
                        listRoot.handleHoverItem = levelHandle.handleRange.start
                    } else if (listRoot.handleHoverLevel === levelHandle.handleLevel) {
                        listRoot.handleHoverLevel = -1
                        listRoot.handleHoverItem = -1
                    }
                }

                onDragStarted: {
                    dragHeightSnapshot = listRoot.levelHandleHeight(handleRange)
                    reorderController.startListRangeDrag(
                                listRoot,
                                levelHandle.handleRange.start,
                                levelHandle.handleRange.end,
                                levelHandle,
                                listRoot.markerCenterXForIndent(levelHandle.handleLevel))
                }
                onDragMoved: function(dx, dy) { reorderController.moveListDrag(dx, dy) }
                onDragFinished: {
                    reorderController.finishListDrag()
                    dragHeightSnapshot = 0
                }
                onDragCanceled: {
                    reorderController.cancelDrag()
                    dragHeightSnapshot = 0
                }
            }
        }
    }

    Item {
        id: endDropSpacer

        readonly property bool active: reorderController.targetBlock === listRoot
                                       && reorderController.targetItem === listRoot.remainingItemCount()
        readonly property alias dropSpace: endDisplacement.beforeSpace
        width: listRoot.width
        height: reorderController.wholeListBlockDrag ? 0 : dropSpace
                + (reorderController.sourceBlock === listRoot ? reorderController.listDragReservedSpace : 0)

        Reorder.ReorderDisplacement {
            id: endDisplacement

            animationEnabled: reorderController.dragging && !reorderController.committingDrop
            targetBefore: endDropSpacer.active
            draggedExtent: reorderController.listDraggedHeight
        }
    }
}
