import QtQuick
import AnyKeep.Editor 1.0
import QtQuick.Controls
import "../reorder" as Reorder
import "support/EditorMarkdownRendering.js" as MarkdownRendering
import "controllers" as Controllers

ListView {
    id: root
    property var blockModel: typeof noteBlockModel !== "undefined" ? noteBlockModel : null
    property var editorBackend: typeof noteEditor !== "undefined" ? noteEditor : null
    property var platformBackend: typeof qmlNoteEditor !== "undefined" ? qmlNoteEditor : null
    property var audioTranscriptionController: null
    property bool mediaFullScreen: false
    signal exitMediaFullScreen()
    readonly property color documentBackgroundColor: palette.base
    readonly property color documentTextColor: palette.text
    readonly property color documentSecondaryTextColor: palette.placeholderText
    readonly property color documentCardColor: palette.alternateBase
    readonly property color documentCardBorderColor: palette.mid
    property alias activeEditor: focusController.activeEditor
    property alias activeTagLineIndex: focusController.activeTagLineIndex
    property alias selectedMediaIndex: mediaNavigationController.selectedMediaIndex
    property alias selectedAttachmentIndex: mediaNavigationController.selectedAttachmentIndex
    property alias mediaTitleEditorFocused: focusController.mediaTitleEditorFocused
    property alias pendingFocusAddress: focusController.pendingFocusAddress
    property alias pendingEditorState: focusController.pendingEditorState
    property alias focusRequestGeneration: focusController.focusRequestGeneration
    property alias editors: focusController.editors
    property alias selectionAnchorEditor: selectionController.selectionAnchorEditor
    property alias selectionAnchorPosition: selectionController.selectionAnchorPosition
    property alias wholeDocumentSelected: selectionController.wholeDocumentSelected
    property alias editorRegistrations: focusController.editorRegistrations
    property alias fullSelectionPasses: selectionController.fullSelectionPasses
    property alias editorOrderPasses: focusController.editorOrderPasses
    property alias selectionSpansEditors: selectionController.selectionSpansEditors
    property alias documentSelectionStartEditor: selectionController.documentSelectionStartEditor
    property alias documentSelectionStartPosition: selectionController.documentSelectionStartPosition
    property alias documentSelectionEndEditor: selectionController.documentSelectionEndEditor
    property alias documentSelectionEndPosition: selectionController.documentSelectionEndPosition
    property alias documentSelectionAvailable: selectionController.documentSelectionAvailable
    property alias selectionRevision: selectionController.selectionRevision
    readonly property alias addressSelection: selectionController.addressSelection
    readonly property bool touchSelectionActive: touchMode && selectionController.addressSelectionAvailable
    readonly property bool touchSelectionSpansEditors: touchSelectionActive && selectionSpansEditors
    readonly property bool touchSelectionCanCut: touchSelectionActive && selectionController.canCutAddressSelection()
    property alias contextEditor: selectionController.contextEditor
    property alias mouseSelectionActive: selectionController.mouseSelectionActive
    property alias blankSelectionBoundary: selectionController.blankSelectionBoundary
    property alias blankSelectionPressX: selectionController.blankSelectionPressX
    property alias blankSelectionPressY: selectionController.blankSelectionPressY
    property alias blankSelectionMoved: selectionController.blankSelectionMoved
    property alias blankSelectionAnchorEditor: selectionController.blankSelectionAnchorEditor
    property alias blankSelectionAnchorPosition: selectionController.blankSelectionAnchorPosition
    property alias documentSelectionBlankBoundary: selectionController.documentSelectionBlankBoundary
    property alias documentSelectionBlankDirection: selectionController.documentSelectionBlankDirection
    property alias keyboardSelectionAnchorEditor: selectionController.keyboardSelectionAnchorEditor
    property alias keyboardSelectionAnchorPosition: selectionController.keyboardSelectionAnchorPosition
    property alias pendingInsertionBoundary: selectionController.pendingInsertionBoundary
    property alias editTransactionDepth: selectionController.editTransactionDepth
    property alias suppressCursorVisibility: focusController.suppressCursorVisibility
    property alias viewportRestoreGeneration: focusController.viewportRestoreGeneration

    property var currentFindResult: ({})
    property string currentFindText: ""
    signal findRequested()
    signal noteLinkRequested(string href)
    readonly property alias linkEditorPopup: linkEditor
    property bool touchMode: Qt.platform.os === "android" || Qt.platform.os === "ios"
    readonly property font editorFont: typeof mobileApp !== "undefined"
                                       ? Qt.font({ family: Application.font.family,
                                                   pointSize: mobileApp.editorFontSize })
                                       : platformBackend && platformBackend.editorFont !== undefined
                                         ? platformBackend.editorFont : Application.font
    readonly property real editorPointSize: editorFont.pointSize > 0
                                            ? editorFont.pointSize : Application.font.pointSize
    onEditorFontChanged: {
        Qt.callLater(function() {
            if (root.platformBackend)
                root.platformBackend.rehighlight()
        })
    }
    readonly property int blockSpacing: Math.max(touchMode ? 8 : 1,
                                                 Math.round(editorFontMetrics.height * (touchMode ? 0.8 : 0.6)))
    readonly property int baseEditorInset: Math.max(touchMode ? 14 : 8,
                                                    Math.round(editorFontMetrics.height * (touchMode ? 0.9 : 0.67)))
    readonly property int listLevelHandleGutter: touchMode ? 18 : 14
    readonly property int editorInset: baseEditorInset + Math.max(0, listLevelHandleGutter - 5)
    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property int reorderHandleWidth: touchMode ? 36 : listLevelHandleGutter
    readonly property int leadingEditorInset: touchMode ? Math.max(editorInset, reorderHandleWidth + 4) : editorInset
    readonly property var blockReorderRange: selectionController.blockReorderRange()
    readonly property var listItemReorderRange: selectionController.listItemReorderRange()
    readonly property int listIndent: Math.max(touchMode ? 24 : 20,
                                               Math.round(editorFontMetrics.averageCharacterWidth * 4))
    readonly property int listMarkerWidth: Math.max(touchMode ? 44 : 24,
                                                    Math.round(editorFontMetrics.averageCharacterWidth
                                                               * (touchMode ? 4 : 3)))
    readonly property real editorFontMetricsHeight: editorFontMetrics.height
    readonly property real editorFontAverageCharacterWidth: editorFontMetrics.averageCharacterWidth
    property bool noteHovered: false
    property bool windowHovered: false
    readonly property int scrollBarInset: !touchMode && verticalScrollBar.visible
                                           ? Math.ceil(verticalScrollBar.width) : 0
    model: blockModel
    // The editor has no current row. ListView's own current item would take
    // delegate focus when rows change, and its key navigation scrolls to that
    // row (for example on Down while an image is selected), jumping to the
    // top of the note.
    currentIndex: -1
    keyNavigationEnabled: false
    highlightFollowsCurrentItem: false
    onModelChanged: currentIndex = -1
    // ListView estimates contentHeight from instantiated delegates. Editor
    // blocks vary from one-line paragraphs to very tall code blocks, so the
    // estimate otherwise changes while scrolling and makes the desktop
    // scrollbar jump. Keep every realistic desktop note instantiated; retain
    // a smaller cache on touch devices where memory pressure matters more.
    cacheBuffer: touchMode ? Math.max(4096, height * 4) : 1000000
    spacing: blockSpacing
    clip: true
    topMargin: baseEditorInset
    bottomMargin: baseEditorInset
    boundsBehavior: touchMode ? Flickable.DragAndOvershootBounds : Flickable.StopAtBounds
    activeFocusOnTab: true
    focus: true

    function resetFind() {
        currentFindResult = ({})
        currentFindText = ""
    }

    function findNext(text, backwards, takeFocus) {
        if (!blockModel || !text || text.length === 0)
            return false
        if (takeFocus === undefined)
            takeFocus = true
        flushPendingEditorChanges()
        if (currentFindText !== text) {
            currentFindText = text
            currentFindResult = ({})
        }
        const result = blockModel.findText(text, currentFindResult, Boolean(backwards), false)
        if (!result || result.blockIndex === undefined)
            return false
        currentFindResult = result
        const address = {
            blockIndex: Number(result.blockIndex),
            listItemIndex: Number(result.listItemIndex),
            tableCellIndex: Number(result.tableCellIndex),
            field: String(result.field),
            cursorPosition: Number(result.start) + Number(result.length),
            selectionStart: Number(result.start),
            selectionEnd: Number(result.start) + Number(result.length),
            atEnd: false
        }
        if (takeFocus)
            return focusEditorAddress(address)

        focusController.revealBlock(address.blockIndex, address)
        function revealWithoutFocus() {
            const editor = editorForAddress(address)
            if (!editor)
                return false
            if (editor.sourceTextPending && typeof editor.applyPendingSourceText === "function")
                editor.applyPendingSourceText()
            setEditorSelection(editor, address.selectionStart, address.selectionEnd)
            focusController.revealEditorRange(editor, address.selectionStart, address.selectionEnd)
            return true
        }
        if (!revealWithoutFocus())
            Qt.callLater(revealWithoutFocus)
        return true
    }

    property var registeredEditorBackend: null

    function registerEditorBackendView() {
        if (registeredEditorBackend === editorBackend)
            return

        if (registeredEditorBackend
                && typeof registeredEditorBackend.unregisterEditorView === "function")
            registeredEditorBackend.unregisterEditorView(root)

        registeredEditorBackend = editorBackend
        if (registeredEditorBackend
                && typeof registeredEditorBackend.registerEditorView === "function")
            registeredEditorBackend.registerEditorView(root)
    }

    Component.onCompleted: registerEditorBackendView()
    Component.onDestruction: {
        if (registeredEditorBackend
                && typeof registeredEditorBackend.unregisterEditorView === "function")
            registeredEditorBackend.unregisterEditorView(root)
        registeredEditorBackend = null
    }
    onEditorBackendChanged: registerEditorBackendView()

    ScrollBar.vertical: ScrollBar {
        id: verticalScrollBar
        policy: root.touchMode ? ScrollBar.AlwaysOff : ScrollBar.AsNeeded
        readonly property bool emphasized: root.windowHovered || root.noteHovered || hovered || active || pressed

        // Drawn entirely here, the same under every style. Desktop styles
        // such as KDE's org.kde.desktop paint a native scrollbar, with its
        // own size and animations, as the background under this thumb.
        hoverEnabled: true
        // The edges are set one by one: a style may bind them, which would
        // override a plain padding.
        topPadding: 2
        bottomPadding: 2
        leftPadding: 2
        rightPadding: 2
        implicitWidth: implicitContentWidth + leftPadding + rightPadding
        implicitHeight: implicitContentHeight + topPadding + bottomPadding
        minimumSize: orientation === Qt.Horizontal ? height / Math.max(1, width)
                                                   : width / Math.max(1, height)
        background: null

        // Reveal on note hover; retain a faint thumb when the pointer leaves.
        contentItem: Rectangle {
            implicitWidth: 6
            implicitHeight: 6
            radius: width / 2
            color: root.documentTextColor
            opacity: verticalScrollBar.size >= 1 ? 0
                     : verticalScrollBar.pressed ? 0.85
                     : verticalScrollBar.hovered ? 0.7
                     : verticalScrollBar.emphasized ? 0.55 : 0.3

            Behavior on opacity {
                enabled: verticalScrollBar.size < 1 && !verticalScrollBar.pressed
                SequentialAnimation {
                    PauseAnimation { duration: verticalScrollBar.emphasized ? 0 : 450 }
                    NumberAnimation { duration: verticalScrollBar.emphasized ? 70 : 300 }
                }
            }
        }
    }

    FontMetrics {
        id: editorFontMetrics
        font: root.editorFont
    }

    SystemPalette {
        id: editorPalette
    }

    EditorReorderController {
        id: editorReorderController
        editorView: root
        blockModel: root.blockModel
    }

    function markdownForRendering(source) {
        return MarkdownRendering.markdownForRendering(source)
    }

    function markdownTableCellForRendering(source) {
        return MarkdownRendering.markdownTableCellForRendering(source)
    }


    Controllers.EditorFocusController {
        id: focusController
        editorView: root
        blockModel: root.blockModel
        editorBackend: root.editorBackend
    }

    Controllers.EditorSelectionController {
        id: selectionController
        editorView: root
        blockModel: root.blockModel
        editorBackend: root.editorBackend
        platformBackend: root.platformBackend
        focusCoordinator: focusController
    }

    Item {
        id: selectionHandles
        parent: root
        anchors.fill: parent
        z: 30
        visible: root.touchMode && root.addressSelection !== null
        property int draggingHandle: -1
        property point dragPosition: Qt.point(0, 0)

        function moveHandle(index, position) {
            dragPosition = position
            selectionController.updateTouchSelection(index,
                Math.max(0, Math.min(root.width - 1, position.x)),
                Math.max(1, Math.min(root.height - 1, position.y)))
        }

        Timer {
            interval: 16
            repeat: true
            running: selectionHandles.draggingHandle >= 0
                     && (selectionHandles.dragPosition.y < 24 || selectionHandles.dragPosition.y > root.height - 24)
            onTriggered: {
                const minimum = root.originY - root.topMargin
                const maximum = Math.max(minimum, root.originY + root.contentHeight + root.bottomMargin - root.height)
                const direction = selectionHandles.dragPosition.y < 24 ? -1 : 1
                const next = Math.max(minimum, Math.min(maximum, root.contentY + direction * 9))
                if (next !== root.contentY)
                    root.contentY = next
                selectionHandles.moveHandle(selectionHandles.draggingHandle, selectionHandles.dragPosition)
            }
        }

        Repeater {
            model: 2
            delegate: Item {
                id: handle
                required property int index
                readonly property var endpoint: selectionController.addressSelectionHandle(index)
                objectName: index === 0 ? "selectionStartHandle" : "selectionEndHandle"
                width: 36
                height: 36
                x: endpoint ? endpoint.x - width / 2 : 0
                y: endpoint ? endpoint.y - 7 : 0
                visible: drag.active || (endpoint !== null && endpoint.y >= 0 && endpoint.y < root.height)

                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.top: parent.top
                    anchors.topMargin: 5
                    width: 16
                    height: 16
                    radius: 8
                    color: root.palette.highlight
                }

                DragHandler {
                    id: drag
                    target: null
                    acceptedDevices: PointerDevice.TouchScreen | PointerDevice.Stylus
                    grabPermissions: PointerHandler.CanTakeOverFromAnything
                    property point offset: Qt.point(0, 0)

                    function updateSelection() {
                        const point = root.mapFromItem(null, centroid.scenePosition)
                        selectionHandles.moveHandle(handle.index,
                            Qt.point(point.x - offset.x, point.y - offset.y - 1))
                    }

                    onActiveChanged: {
                        if (active) {
                            const press = root.mapFromItem(null, centroid.scenePressPosition)
                            const end = handle.endpoint
                            offset = end ? Qt.point(press.x - end.x, press.y - end.y) : Qt.point(0, 0)
                            selectionHandles.draggingHandle = handle.index
                            updateSelection()
                        } else if (selectionHandles.draggingHandle === handle.index) {
                            selectionHandles.draggingHandle = -1
                            if (!root.touchSelectionActive)
                                selectionController.clearDocumentSelection()
                        }
                    }
                    onActiveTranslationChanged: if (active) updateSelection()
                }
            }
        }
    }

    function blockInReorderRange(row) {
        const range = blockReorderRange
        return range !== null && row >= range.first && row <= range.last
    }

    function listHasReorderSelection(row) {
        return listItemReorderRange !== null && row === listItemReorderRange.block
    }

    Reorder.BlockReorderHandle {
        id: rangeReorderHandle
        objectName: root.listItemReorderRange ? "listItemRangeReorderHandle" : "blockRangeReorderHandle"
        parent: root
        readonly property var viewportSpan: {
            const scrollY = root.contentY
            root.contentHeight
            const itemRange = root.listItemReorderRange
            if (itemRange) {
                const block = root.itemAtIndex(itemRange.block)
                const list = block ? block.item : null
                if (!list || typeof list.rowAt !== "function")
                    return null
                list.itemsRevision
                const firstItem = list.rowAt(itemRange.first)
                const lastItem = list.rowAt(itemRange.last)
                if (!firstItem || !lastItem)
                    return null
                const start = selectionController.mapSelectionHandle(firstItem, 0, 0).y
                const end = selectionController.mapSelectionHandle(lastItem, 0,
                                  lastItem.naturalHeight - lastItem.trailingSpace).y
                const top = Math.max(0, start)
                const bottom = Math.min(root.height, end)
                return top < bottom ? { top: top, bottom: bottom,
                                         indent: list.rangeIndent(itemRange.first, itemRange.last + 1) } : null
            }
            const range = root.blockReorderRange
            if (!range)
                return null
            const first = root.itemAtIndex(range.first)
            const last = root.itemAtIndex(range.last)
            if (!first) {
                let row = root.indexAt(1, scrollY + 1)
                if (row < 0)
                    row = root.indexAt(1, scrollY + root.spacing + 1)
                if (!root.blockInReorderRange(row))
                    return null
            }
            const top = first ? Math.max(0, first.y - scrollY) : 0
            const bottom = last ? Math.min(root.height, last.y + last.height - scrollY) : root.height
            return top < bottom ? { top: top, bottom: bottom, indent: 0 } : null
        }
        property var dragStartSpan: null
        readonly property var handleSpan: dragging && dragStartSpan ? dragStartSpan : viewportSpan
        visible: dragging || (viewportSpan !== null && !root.mouseSelectionActive
                              && selectionHandles.draggingHandle < 0 && !editorReorderController.dragging)
        fullHeight: true
        holdBeforeTouchDrag: root.touchMode
        touchScrollItem: root
        fadeDuration: 0
        opacity: editorReorderController.dragging ? 0 : 1
        Accessible.name: root.listItemReorderRange ? qsTr("Move selected list items") : qsTr("Move selected blocks")
        handleColor: root.palette.highlight
        readonly property real leadingOffset: (handleSpan ? handleSpan.indent : 0) * root.listIndent
        x: root.rightToLeft ? root.width - root.scrollBarInset - root.leadingEditorInset - leadingOffset
                            : root.leadingEditorInset - width + leadingOffset
        y: handleSpan ? handleSpan.top : 0
        width: root.reorderHandleWidth
        height: handleSpan ? handleSpan.bottom - handleSpan.top : 0
        z: 25
        onDragStarted: {
            dragStartSpan = viewportSpan
            const itemRange = root.listItemReorderRange
            if (itemRange) {
                const block = root.itemAtIndex(itemRange.block)
                if (block && block.item)
                    editorReorderController.startSelectedListRangeDrag(block.item, itemRange.first,
                                                                       itemRange.last + 1, rangeReorderHandle)
                return
            }
            const range = root.blockReorderRange
            if (range)
                editorReorderController.startBlockRangeDrag(range.first, range.last, rangeReorderHandle,
                                                           pressScenePosition)
        }
        onDragMoved: function(dx, dy) { editorReorderController.moveBlockDrag(dx, dy) }
        onDragFinished: {
            editorReorderController.finishBlockDrag()
            dragStartSpan = null
        }
        onDragCanceled: {
            editorReorderController.cancelDrag()
            dragStartSpan = null
        }
    }

    Controllers.EditorMediaNavigationController {
        id: mediaNavigationController
        editorView: root
        blockModel: root.blockModel
        editorBackend: root.editorBackend
        focusCoordinator: focusController
    }

    EditorContextMenu {
        id: sharedContextMenu
        controller: root
        editorBackend: root.editorBackend
        platformBackend: root.platformBackend
    }

    function registerEditor(editor) {
        focusController.registerEditor(editor)
        selectionController.projectAddressSelection(editor, true)
    }
    function projectAddressSelection(editor) { selectionController.projectAddressSelection(editor) }
    function beginTouchSelection(editor, x, y) { return selectionController.beginTouchSelection(editor, x, y) }
    function restoreAddressSelection(selection) {
        selectionController.setAddressSelection(selection.anchor, selection.end)
    }
    function unregisterEditor(editor) { return focusController.unregisterEditor(editor) }
    function scheduleCursorVisibility(editor) {
        if (!selectionController.addressSelection)
            focusController.scheduleCursorVisibility(editor)
    }
    function ensureEditorCursorVisible(editor) { return focusController.ensureEditorCursorVisible(editor) }
    function orderedEditors() { return focusController.orderedEditors() }
    function editorAddress(editor, position) { return focusController.editorAddress(editor, position) }
    function captureEditorState() { return focusController.captureEditorState() }
    function documentHistoryOwnsFocus() { return focusController.documentHistoryOwnsFocus() }
    function addressMatchesEditor(address, editor, exact) { return focusController.addressMatchesEditor(address, editor, exact) }
    function editorForAddress(address, candidate) { return focusController.editorForAddress(address, candidate) }
    function applyEditorAddress(editor, address) { return focusController.applyEditorAddress(editor, address) }
    function preserveViewportAt(requestedY) { return focusController.preserveViewportAt(requestedY) }
    function tryRestorePendingEditorState() { return focusController.tryRestorePendingEditorState() }
    function tryPendingEditorFocus(candidate) { return focusController.tryPendingEditorFocus(candidate) }
    function focusEditorAddress(address) { return focusController.focusEditorAddress(address) }
    function restoreEditorState(state) { return focusController.restoreEditorState(state) }
    function editorGeometry(index) { return focusController.editorGeometry(index) }
    function activeEditorIndex() { return focusController.activeEditorIndex() }
    function editorIsBold(index) { return focusController.editorIsBold(index) }
    function selectedEditorCount() { return focusController.selectedEditorCount() }
    function editorAtPoint(x, y) { return focusController.editorAtPoint(x, y) }
    function insertExternalTextAtPoint(value, x, y, codeLanguage, detectedCode) { return focusController.insertExternalTextAtPoint(value, x, y, codeLanguage, detectedCode) }
    function captureSpeechInsertionTarget() { return focusController.captureSpeechInsertionTarget() }
    function insertTextIntoEditor(editor, value, address) { return focusController.insertTextIntoEditor(editor, value, address) }
    function insertTextAtTarget(value, target) { return focusController.insertTextAtTarget(value, target) }
    function insertTextAtCursor(value) { return focusController.insertTextAtCursor(value) }
    function focusInitialEditor() { return focusController.focusInitialEditor() }
    function focusTagLineBlock(blockIndex, atEnd, focusDraft) { return focusController.focusTagLineBlock(blockIndex, atEnd, focusDraft) }
    function focusBlock(blockIndex, atEnd, position) { return focusController.focusBlock(blockIndex, atEnd, position) }
    function focusAfterListItemsRemoved(blockIndex, firstItem) {
        return focusController.focusAfterListItemsRemoved(blockIndex, firstItem)
    }
    function focusBlockAtMarkdownSourcePosition(blockIndex, sourcePosition) {
        return focusController.focusBlockAtMarkdownSourcePosition(blockIndex, sourcePosition)
    }
    function firstEditorIn(item) { return focusController.firstEditorIn(item) }
    function focusPendingBlock() { return focusController.focusPendingBlock() }
    function focusDocumentEnd() { return focusController.focusDocumentEnd() }
    function refreshSelectionState() { return selectionController.refreshSelectionState() }
    function scheduleSelectionStateRefresh() { return selectionController.scheduleSelectionStateRefresh() }
    function selectionAnchorAtBoundary(boundary, direction) { return selectionController.selectionAnchorAtBoundary(boundary, direction) }
    function beginBlankAreaSelection(boundary, x, y) { return selectionController.beginBlankAreaSelection(boundary, x, y) }
    function updateBlankAreaSelection(x, y) { return selectionController.updateBlankAreaSelection(x, y) }
    function applyMouseDocumentSelection(anchorEditor, anchorPosition, x, y) {
        return selectionController.applyMouseDocumentSelection(anchorEditor, anchorPosition, x, y)
    }
    function finishBlankAreaSelection() { return selectionController.finishBlankAreaSelection() }
    function cancelBlankAreaSelection() { return selectionController.cancelBlankAreaSelection() }
    function insertParagraphAtBoundary(row) { return selectionController.insertParagraphAtBoundary(row) }
    function scheduleDiscardEmptyInsertedParagraph(editor) { return selectionController.scheduleDiscardEmptyInsertedParagraph(editor) }
    function clearPendingInsertionBoundary() { return selectionController.clearPendingInsertionBoundary() }
    function handleEmptyTextBlockDeletion(event, editor) { return selectionController.handleEmptyTextBlockDeletion(event, editor) }
    function clearDocumentSelection() { return selectionController.clearDocumentSelection() }
    function flushPendingEditorChanges() { return selectionController.flushPendingEditorChanges() }
    function beginEditTransaction(kind, flushEditors) { return selectionController.beginEditTransaction(kind, flushEditors) }
    function endEditTransaction() { return selectionController.endEditTransaction() }
    function runEditTransaction(kind, callback, flushEditors) { return selectionController.runEditTransaction(kind, callback, flushEditors) }
    function prepareForStructuralMutation(exceptEditor) { return selectionController.prepareForStructuralMutation(exceptEditor) }
    function prepareForHistoryRestore() { return selectionController.prepareForHistoryRestore() }
    function setEditorSelection(editor, start, end) { return selectionController.setEditorSelection(editor, start, end) }
    function handleKeyboardSelection(event, editor) { return selectionController.handleKeyboardSelection(event, editor) }
    function applyDocumentSelection(anchorEditor, anchorPosition, focusEditor, focusPosition, preserveBlankBoundary) { return selectionController.applyDocumentSelection(anchorEditor, anchorPosition, focusEditor, focusPosition, preserveBlankBoundary) }
    function hasDocumentSelection() { return selectionController.hasDocumentSelection() }
    function structuralBlockSelected(blockIndex) { return selectionController.structuralBlockSelected(blockIndex) }
    function selectedDocumentText() { return selectionController.selectedDocumentText() }
    function selectedDocumentMarkdown() { return selectionController.selectedDocumentMarkdown() }
    function selectionNeedsStructure(ranges) { return selectionController.selectionNeedsStructure(ranges) }
    function structuredSelectionRanges(includeBoundaryEditors) { return selectionController.structuredSelectionRanges(includeBoundaryEditors) }
    function fullySelectedTableBlock(ranges) { return selectionController.fullySelectedTableBlock(ranges) }
    function copyDocumentSelection() { return selectionController.copyDocumentSelection() }
    function copyDocumentSelectionAsMarkdown() { return selectionController.copyDocumentSelectionAsMarkdown() }
    function copyDocumentSelectionToPrimary() { return selectionController.copyDocumentSelectionToPrimary() }
    function copyActiveSelection() { return selectionController.copyActiveSelection() }
    function renameAudioBlock(blockIndex, title) { return selectionController.renameAudioBlock(blockIndex, title) }
    function pasteStructuredSelection(editor) { return selectionController.pasteStructuredSelection(editor) }
    function pasteClipboard() { return selectionController.pasteClipboard() }
    function cutDocumentSelection() { return selectionController.cutDocumentSelection() }
    function cutActiveSelection() { return selectionController.cutActiveSelection() }
    function deleteStructuredSelection(backwards) { return selectionController.deleteStructuredSelection(backwards) }
    function replaceStructuredSelectionWithText(value, focusEditor) {
        return selectionController.replaceStructuredSelectionWithText(value, focusEditor)
    }
    function deleteStructuredSelectionImpl(backwards) { return selectionController.deleteStructuredSelectionImpl(backwards) }
    function selectCurrentLine() { return selectionController.selectCurrentLine() }
    function selectCurrentBlock() { return selectionController.selectCurrentBlock() }
    function selectAllDocument() { return selectionController.selectAllDocument() }
    function selectMediaBlock(blockIndex) { return mediaNavigationController.selectMediaBlock(blockIndex) }
    function clearMediaSelection() { return mediaNavigationController.clearMediaSelection() }
    function selectAttachmentBlock(blockIndex) { return mediaNavigationController.selectAttachmentBlock(blockIndex) }
    function navigateBlock(index, direction, createParagraph) { return mediaNavigationController.navigateBlock(index, direction, createParagraph) }
    function navigateMediaBlock(index, direction) { return mediaNavigationController.navigateMediaBlock(index, direction) }
    function focusAttachmentBlock(blockIndex) { return mediaNavigationController.focusAttachmentBlock(blockIndex) }
    function clearAttachmentSelection() { return mediaNavigationController.clearAttachmentSelection() }
    function isMediaBlockType(type) { return mediaNavigationController.isMediaBlockType(type) }
    function focusMediaBlock(blockIndex) { return mediaNavigationController.focusStructuralMediaBlock(blockIndex) }
    function focusAfterMediaRemoval(blockIndex) { return mediaNavigationController.focusAfterMediaRemoval(blockIndex) }
    function removeTableBlock(blockIndex, backwards) { return mediaNavigationController.removeTableBlock(blockIndex, backwards) }
    function focusFollowingBlock(blockIndex, appendIfMissing) { return mediaNavigationController.focusFollowingBlock(blockIndex, appendIfMissing) }
    function focusPrecedingBlock(blockIndex) { return mediaNavigationController.focusPrecedingBlock(blockIndex) }
    function hasOnlyMediaFollowing(blockIndex) { return mediaNavigationController.hasOnlyMediaFollowing(blockIndex) }
    function removeMediaBlock(blockIndex, focusAfter) { return mediaNavigationController.removeMediaBlock(blockIndex, focusAfter) }
    function removeAttachmentBlock(blockIndex, focusAfter) { return mediaNavigationController.removeAttachmentBlock(blockIndex, focusAfter) }
    function handleAdjacentImageDeletion(event, editor) { return mediaNavigationController.handleAdjacentImageDeletion(event, editor) }
    function handleAdjacentTextBlockMerge(event, editor) { return mediaNavigationController.handleAdjacentTextBlockMerge(event, editor) }
    function handleStructuredEnter(event, editor) { return mediaNavigationController.handleStructuredEnter(event, editor) }
    function handleBlockBoundaryNavigation(event, editor) { return mediaNavigationController.handleBlockBoundaryNavigation(event, editor) }

    function pastePrimaryAtDocumentEnd() {
        if (!blockModel || !editorBackend)
            return false

        // A newly-created note already owns its title text block. Clicking the
        // trailing blank area must not manufacture a body paragraph before
        // pasting, otherwise the first real line can never become the title.
        // Reuse that title editor when the whole document is still empty.
        const existingEditors = orderedEditors()
        let emptyTitleEditor = null
        let documentHasContent = false
        for (const candidate of existingEditors) {
            if (candidate && candidate.length > 0
                    && String(candidate.currentPlainText ? candidate.currentPlainText() : candidate.text).trim().length > 0) {
                documentHasContent = true
                break
            }
            if (candidate && candidate.titleDocument)
                emptyTitleEditor = candidate
        }

        if (!documentHasContent && emptyTitleEditor) {
            activeEditor = emptyTitleEditor
            emptyTitleEditor.forceActiveFocus()
            return runEditTransaction("paste-primary", function() {
                const end = editorBackend.pastePrimarySelection(
                                emptyTitleEditor.textDocument, 0, emptyTitleEditor.length)
                if (end < 0)
                    return false
                emptyTitleEditor.cursorPosition = end
                emptyTitleEditor.commitText(false)
                emptyTitleEditor.rememberPlainText()
                return true
            })
        }

        const boundary = count
        if (!insertParagraphAtBoundary(boundary))
            return false
        Qt.callLater(function() {
            const editor = activeEditor
            if (!editor || editor.blockIndex < 0)
                return
            runEditTransaction("paste-primary", function() {
                const end = editorBackend.pastePrimarySelection(
                                editor.textDocument, editor.cursorPosition, editor.cursorPosition)
                if (end < 0)
                    return false
                editor.cursorPosition = end
                editor.commitText(false)
                editor.rememberPlainText()
                return true
            })
        })
        return true
    }

    function insertionBlockIndex() {
        if (pendingInsertionBoundary >= 0)
            return Math.max(0, Math.min(pendingInsertionBoundary, count))
        if (pendingFocusAddress && Number(pendingFocusAddress.blockIndex) >= 0)
            return Number(pendingFocusAddress.blockIndex) + 1
        if (activeTagLineIndex >= 0)
            return activeTagLineIndex + 1
        if (selectedMediaIndex >= 0)
            return selectedMediaIndex + 1
        if (selectedAttachmentIndex >= 0)
            return selectedAttachmentIndex + 1
        return activeEditor && activeEditor.blockIndex >= 0 ? activeEditor.blockIndex + 1 : count
    }

    function insertionRowAtPoint(x, y) {
        let lastVisibleRow = 0
        for (let row = 0; row < count; ++row) {
            const block = itemAtIndex(row)
            if (!block)
                continue
            const position = block.mapToItem(root, 0, 0)
            if (y < position.y + block.height / 2)
                return row
            lastVisibleRow = row + 1
        }
        return Math.min(count, lastVisibleRow)
    }

    function insertTableBlock() {
        return runEditTransaction("insert-table", function() {
            const row = insertionBlockIndex()
            blockModel.insertTable(row)
            focusBlock(row)
            return true
        })
    }

    function replaceTypedCodeFence(editor, start, end) {
        if (!editorBackend || !blockModel || !blockModel.markdown || !editor
                || editor.titleDocument || editor.blockIndex <= 0
                || blockModel.blockTypeAt(editor.blockIndex) !== NoteBlockType.Text)
            return false
        const row = editor.blockIndex
        const before = editor.markdownRange(0, start).trim()
        const after = editor.markdownRange(end, editor.length).trim()
        return runEditTransaction("typed-code-fence", function() {
            // Reuse the same single-row structural replacement as dropping
            // code at a text cursor. Both keyboard and IME input are intercepted
            // before the final character reaches the text document.
            prepareForStructuralMutation(editor)
            const insertedRow = editorBackend.insertDroppedCodeBlock(row, before, after, "", "")
            if (insertedRow < 0)
                return false
            pendingInsertionBoundary = -1
            focusBlock(insertedRow, false, 0)
            return true
        })
    }

    function insertCodeBlock(language) {
        return runEditTransaction("insert-code-block", function() {
            const row = insertionBlockIndex()
            if (pendingInsertionBoundary >= 0 && row < blockModel.rowCount()
                    && blockModel.isExplicitEmptyTextBlock(row))
                blockModel.removeBlock(row)
            pendingInsertionBoundary = -1
            blockModel.insertCodeBlock(row, language || "")
            focusBlock(row)
            return true
        })
    }

    function insertBlockQuoteBlock() {
        if (hasDocumentSelection())
            return convertActiveToQuote(true)
        return runEditTransaction("insert-or-convert-blockquote", function() {
            if (activeEditor && activeEditor.blockIndex >= 0 && !cursorTouchesTitle(activeEditor)) {
                const sourcePosition = activeEditor.markdownSourcePosition()
                const focusSourcePosition
                        = blockModel.sourcePositionInParagraph(activeEditor.blockIndex, sourcePosition)
                const converted = blockModel.convertTextBlockToQuote(activeEditor.blockIndex,
                                                                     sourcePosition, true)
                if (converted >= 0) {
                    focusBlockAtMarkdownSourcePosition(converted, focusSourcePosition)
                    return true
                }
            }
            const row = insertionBlockIndex()
            blockModel.insertBlockQuote(row)
            focusBlock(row)
            return true
        })
    }

    function captureListConversionTarget() { return selectionController.captureListConversionTarget() }

    function insertListBlock(type) { return insertListAtTarget(type, captureListConversionTarget()) }

    function insertListAtTarget(type, target) {
        if (target && target.hasSelection)
            return selectionController.convertListSelection(type, target)
        return runEditTransaction("insert-or-convert-list", function() {
            if (activeEditor && activeEditor.blockIndex >= 0 && !activeEditor.titleDocument
                    && !selectionSpansEditors) {
                if (convertTextEditorToList(activeEditor, type))
                    return true
            }
            if (activeEditor && activeEditor.blockIndex >= 0 && !activeEditor.titleDocument) {
                const activeBlock = activeEditor.blockIndex
                if (blockModel.convertListLevel(activeBlock, activeEditor.listItemIndex, type))
                    return true
                if (blockModel.isExplicitEmptyTextBlock(activeBlock)) {
                    prepareForStructuralMutation()
                    blockModel.removeBlock(activeBlock)
                    blockModel.insertList(activeBlock, type)
                    focusBlock(activeBlock)
                    return true
                }
            }
            const row = insertionBlockIndex()
            blockModel.insertList(row, type)
            focusBlock(row)
            return true
        })
    }

    function convertTextEditorToList(editor, type) {
        if (!editor || editor.blockIndex < 0 || editor.titleDocument || editor.codeDocument
                || !editorBackend.markdown || blockModel.blockTypeAt(editor.blockIndex) !== NoteBlockType.Text)
            return false
        let sourceStart = editor.markdownRange(0, editor.selectionStart).length
        let sourceEnd = editor.markdownRange(0, editor.selectionEnd).length
        const sourceCursor = editor.markdownRange(0, editor.cursorPosition).length
        if (sourceStart === sourceEnd) {
            const text = blockModel.blockTextAt(editor.blockIndex)
            // Preserve a collapsed cursor for an empty paragraph. The model
            // understands that as a structural paragraph target and replaces
            // it in place. Non-empty paragraphs still expand to one source
            // character so the containing paragraph can be resolved.
            const atEmptyParagraph = text.length === 0
                    || (sourceCursor === 0 && text.indexOf("\n\n") === 0)
                    || (sourceCursor === text.length && text.endsWith("\n\n"))
                    || (sourceCursor >= 2 && sourceCursor + 2 <= text.length
                        && text.substring(sourceCursor - 2, sourceCursor + 2) === "\n\n\n\n")
            if (!atEmptyParagraph) {
                sourceStart = Math.min(sourceCursor, text.length - 1)
                sourceEnd = sourceStart + 1
            }
        }
        const converted = blockModel.convertTextRangeToList(editor.blockIndex, sourceStart, sourceEnd,
                                                              type, sourceCursor)
        if (!converted.handled)
            return false
        focusEditorAddress({
            blockIndex: Number(converted.row),
            listItemIndex: Number(converted.item),
            tableCellIndex: -1,
            field: "listItem",
            cursorPosition: Number(converted.position),
            selectionStart: Number(converted.position),
            selectionEnd: Number(converted.position)
        })
        return true
    }

    function titleEnd(editor) {
        if (!editor || !editor.titleDocument)
            return -1
        const text = editor.currentPlainText()
        let end = text.length
        for (const separator of ["\n", "\r", "\u2028", "\u2029"]) {
            const position = text.indexOf(separator)
            if (position >= 0)
                end = Math.min(end, position)
        }
        return end
    }

    function cursorTouchesTitle(editor) {
        const end = titleEnd(editor)
        return end >= 0 && editor.cursorPosition <= end
    }

    function selectionTouchesTitle(editor) {
        const end = titleEnd(editor)
        if (end < 0)
            return false
        if (editor.selectionStart === editor.selectionEnd)
            return editor.cursorPosition <= end
        return editor.selectionStart < end
    }

    function convertActiveToHeading(level) {
        if (!activeEditor || activeEditor.blockIndex < 0 || activeEditor.codeDocument
                || cursorTouchesTitle(activeEditor))
            return false
        if (level === 0 && activeEditor.editorField === "blockquote")
            return convertActiveToQuote(false)
        return runEditTransaction("convert-heading", function() {
            const sourcePosition = activeEditor.markdownSourcePosition()
            const focusSourcePosition = level === 0
                    ? blockModel.sourcePositionAfterTextCoalesce(activeEditor.blockIndex, sourcePosition)
                    : blockModel.sourcePositionInParagraph(activeEditor.blockIndex, sourcePosition)
            const row = blockModel.convertTextBlockToHeading(activeEditor.blockIndex, sourcePosition, level)
            if (row < 0)
                return false
            focusBlockAtMarkdownSourcePosition(row, focusSourcePosition)
            return true
        })
    }

    function convertActiveToQuote(quote) {
        if (!activeEditor || activeEditor.blockIndex < 0 || activeEditor.codeDocument
                || cursorTouchesTitle(activeEditor))
            return false
        return runEditTransaction("convert-blockquote", function() {
            if (quote && activeEditor.selectionStart !== activeEditor.selectionEnd
                    && !selectionSpansEditors) {
                const visualStart = activeEditor.selectionStart
                const visualEnd = activeEditor.selectionEnd
                const sourceStart = activeEditor.markdownRange(0, visualStart).length
                const sourceEnd = activeEditor.markdownRange(0, visualEnd).length
                const cursorAtStart = activeEditor.cursorPosition === visualStart
                const result = blockModel.convertTextRangeToQuote(activeEditor.blockIndex,
                                                                  sourceStart, sourceEnd)
                if (!result.handled)
                    return false
                focusEditorAddress({
                    blockIndex: Number(result.row),
                    markdownSourcePosition: cursorAtStart ? Number(result.selectionStart)
                                                          : Number(result.selectionEnd),
                    markdownSelectionStart: Number(result.selectionStart),
                    markdownSelectionEnd: Number(result.selectionEnd)
                })
                return true
            }
            const sourcePosition = activeEditor.markdownSourcePosition()
            const focusSourcePosition = !quote
                    ? blockModel.sourcePositionAfterTextCoalesce(activeEditor.blockIndex, sourcePosition)
                    : blockModel.sourcePositionInParagraph(activeEditor.blockIndex, sourcePosition)
            const row = blockModel.convertTextBlockToQuote(activeEditor.blockIndex, sourcePosition, Boolean(quote))
            if (row < 0)
                return false
            focusBlockAtMarkdownSourcePosition(row, focusSourcePosition)
            return true
        })
    }

    function applyActiveInlineStyle(style) {
        // Toolbar and shortcut must format the same set of selected editors.
        if (style === "bold" || style === "italic" || style === "strike" || style === "underline")
            return applyInlineFormattingStyle(style, activeEditor)
        if (!editorBackend)
            return false
        if (style === "code" && !hasDocumentSelection()
                && (activeEditor || pendingInsertionBoundary >= 0))
            return insertCodeBlock("")
        if (!activeEditor || activeEditor.editorField === "code")
            return false
        if (selectionTouchesTitle(activeEditor))
            return false
        if (style === "code" && hasDocumentSelection()) {
            const selectedText = selectedDocumentText().replace(/\r\n/g, "\n")
                                                       .replace(/[\r\u2028\u2029]/g, "\n")
            // Inline code is deliberately a one-line operation. Multiline
            // selections either become one code block or remain unchanged if
            // they contain a structural/non-text block.
            if (selectedText.indexOf("\n") >= 0)
                return convertTextSelectionToCodeBlock(selectedText)
        }
        return runEditTransaction("inline-" + style, function() {
            const editor = activeEditor
            const selectionStart = editor.selectionStart
            const selectionEnd = editor.selectionEnd
            applyInlineStyle(editor, style)
            if (selectionStart !== selectionEnd) {
                Qt.callLater(function() {
                    if (!editor)
                        return
                    editor.forceActiveFocus()
                    editor.select(Math.min(selectionStart, editor.length),
                                  Math.min(selectionEnd, editor.length))
                    root.activeEditor = editor
                    root.scheduleCursorVisibility(editor)
                })
            }
            return true
        })
    }

    function activeInlineStyleEnabled(style) {
        if (!activeEditor || !editorBackend || activeEditor.codeDocument
                || selectionTouchesTitle(activeEditor))
            return false
        const pending = activeEditor.pendingInlineValue(style)
        return pending >= 0 ? pending === 1
                            : editorBackend.inlineFormatEnabled(activeEditor.textDocument,
                                                                activeEditor.cursorPosition, style)
    }

    function convertTextSelectionToCodeBlock(plainText) {
        if (!editorBackend.markdown || !hasDocumentSelection() || wholeDocumentSelected)
            return false
        const ranges = structuredSelectionRanges(true)
        if (ranges.length === 0)
            return false
        for (const range of ranges) {
            if (Number(range.blockIndex) <= 0 || blockModel.blockTypeAt(Number(range.blockIndex)) !== NoteBlockType.Text
                    || Number(range.listItemIndex) >= 0 || Number(range.tableCellIndex) >= 0) {
                return false
            }
        }
        if (plainText.indexOf("\n") < 0)
            return false
        return runEditTransaction("selection-to-code-block", function() {
            prepareForStructuralMutation()
            const converted = editorBackend.convertSelectionToCodeBlock(ranges, plainText, "")
            if (!converted.handled)
                return false
            focusBlock(converted.focusRow, true)
            return true
        })
    }

    function editActiveLink() {
        if (!activeEditor || activeEditor.codeDocument || selectionTouchesTitle(activeEditor))
            return false
        openLinkEditor(activeEditor)
        return true
    }

    function handleHeadingShortcut(event, editor) {
        if (!editor || editor.codeDocument)
            return false
        const modifiers = event.modifiers
        if (!(modifiers & Qt.ControlModifier) || modifiers & (Qt.ShiftModifier | Qt.AltModifier | Qt.MetaModifier)
                || event.key < Qt.Key_0 || event.key > Qt.Key_6)
            return false
        if (cursorTouchesTitle(editor))
            return true
        return runEditTransaction("convert-heading", function() {
            const level = event.key - Qt.Key_0
            const sourcePosition = editor.markdownSourcePosition()
            const focusSourcePosition = level === 0
                    ? blockModel.sourcePositionAfterTextCoalesce(editor.blockIndex, sourcePosition)
                    : blockModel.sourcePositionInParagraph(editor.blockIndex, sourcePosition)
            const row = blockModel.convertTextBlockToHeading(editor.blockIndex, sourcePosition, level)
            if (row < 0)
                return false
            focusBlockAtMarkdownSourcePosition(row, focusSourcePosition)
            return true
        })
    }

    function inlineMarkers(event) {
        const primary = event.modifiers & (Qt.ControlModifier | Qt.MetaModifier)
        if (!primary || event.modifiers & Qt.AltModifier)
            return null
        if (event.key === Qt.Key_B && !(event.modifiers & Qt.ShiftModifier))
            return "bold"
        if (event.key === Qt.Key_I && !(event.modifiers & Qt.ShiftModifier))
            return "italic"
        if (event.key === Qt.Key_U && !(event.modifiers & Qt.ShiftModifier))
            return "underline"
        if (event.key === Qt.Key_S && event.modifiers & Qt.ShiftModifier)
            return "strike"
        if (event.key === Qt.Key_QuoteLeft && !(event.modifiers & Qt.ShiftModifier))
            return "code"
        if (event.key === Qt.Key_K && !(event.modifiers & Qt.ShiftModifier))
            return "link"
        return null
    }

    function applyInlineStyle(editor, style) {
        if (!editor || editor.codeDocument)
            return
        const start = editor.selectionStart
        const end = editor.selectionEnd
        if (start === end) {
            editor.togglePendingInlineStyle(style)
            return
        }
        const formattedEnd = root.editorBackend.applyInlineFormat(editor.textDocument, start, end, style)
        if (formattedEnd < 0)
            return
        editor.select(start, formattedEnd)
        editor.commitText(false)
    }

    function openLinkEditor(editor) {
        if (!editor || editor.codeDocument || selectionTouchesTitle(editor)
                || editor.textFormat !== TextEdit.MarkdownText)
            return
        const info = root.editorBackend.linkInfo(editor.textDocument,
                                            editor.selectionStart,
                                            editor.selectionEnd)
        if (!info.valid)
            return
        editor.select(info.start, info.end)
        linkEditor.openFor(editor, info.start, info.end, info.href)
    }

    function openEditorContextMenu(editor, localX, localY) {
        if (!editor)
            return
        editor.forceActiveFocus()
        activeEditor = editor
        const position = editor.positionAt(localX, localY)
        editor.contextWord = ""
        editor.contextSuggestions = []
        const renderedLink = editor.codeDocument ? ({ valid: false })
                                                   : root.editorBackend.linkInfo(editor.textDocument,
                                                                                 position, position)
        const plainLink = editor.codeDocument ? null : editor.plainLinkInfoAtPosition(position)
        editor.contextLink = renderedLink.valid && renderedLink.href.length > 0
                ? renderedLink.href : (plainLink ? plainLink.href : "")
        if (editor.isSpellingError(position)) {
            editor.cursorPosition = position
            editor.selectWord()
            editor.contextWord = editor.selectedText
            editor.contextStart = editor.selectionStart
            editor.contextEnd = editor.selectionEnd
            editor.contextSuggestions = root.platformBackend
                    ? root.platformBackend.spellingSuggestions(editor.contextWord) : []
        } else if (editor.selectionStart === editor.selectionEnd
                   || position < editor.selectionStart || position > editor.selectionEnd) {
            clearDocumentSelection()
            editor.cursorPosition = position
        }
        contextEditor = editor
        const globalPosition = editor.mapToItem(root, localX, localY)
        sharedContextMenu.popup(root, globalPosition.x, globalPosition.y)
    }

    function openCustomDictionaryEditor() {
        customDictionaryDialog.openEditor()
    }

    function hasMultiListItemSelection() {
        let count = 0
        // Toolbar bindings need a read-only query, without the visual-order
        // cache/counter updates in orderedEditors(). Counting needs no order.
        for (const candidate of editors) {
            if (candidate && candidate.visible && candidate.listItemIndex >= 0
                    && candidate.selectionStart !== candidate.selectionEnd
                    && ++count > 1)
                return true
        }
        return false
    }

    // Shared entry point for keyboard shortcuts and toolbar actions. Keep
    // multi-editor formatting in one history transaction.
    function applyInlineFormattingStyle(style, editor) {
        if (!editorBackend)
            return false
        if (selectionController.addressSelectionAvailable) {
            if (style !== "link" && style !== "code")
                return selectionController.formatAddressSelection(style)
            if (selectionSpansEditors)
                return false
        }
        if (style === "link") {
            if (!editor || editor.textFormat !== TextEdit.MarkdownText
                    || hasMultiListItemSelection())
                return false
            const selected = orderedEditors().filter(candidate => candidate.selectionStart !== candidate.selectionEnd
                                                          && !selectionTouchesTitle(candidate))
            openLinkEditor(selected.length === 1 ? selected[0] : editor)
            return true
        }
        if (style === "code") {
            if (hasMultiListItemSelection())
                return false
            if (editor && activeEditor !== editor)
                activeEditor = editor
            return applyActiveInlineStyle("code")
        }
        const selected = orderedEditors().filter(candidate => candidate.selectionStart !== candidate.selectionEnd
                                                  && !selectionTouchesTitle(candidate))
        if (selected.length === 0 && (!editor || editor.codeDocument || selectionTouchesTitle(editor)))
            return false
        return runEditTransaction("inline-format", function() {
            if (selected.length > 1) {
                for (const candidate of selected)
                    applyInlineStyle(candidate, style)
                refreshSelectionState()
            } else if (selected.length === 1) {
                applyInlineStyle(selected[0], style)
            } else {
                applyInlineStyle(editor, style)
            }
            return true
        })
    }

    function handleInlineFormatting(event, editor) {
        const style = inlineMarkers(event)
        return style ? applyInlineFormattingStyle(style, editor) : false
    }

    CustomDictionaryDialog {
        id: customDictionaryDialog
        editorView: root
    }

    LinkEditorPopup {
        id: linkEditor
        editorView: root
    }

    function updateTagCompletion(field, token, excluded, accept) {
        if (!field.activeFocus || !/^[#*][^\s#*]*$/.test(token)) {
            if (tagCompletion.owner === field)
                tagCompletion.dismiss()
            return
        }
        if (tagCompletion.owner !== field) {
            tagCompletion.dismiss()
            tagCompletion.owner = field
            tagCompletion.names = editorBackend.availableTagNames()
        }
        if (tagCompletion.token === token)
            return
        tagCompletion.token = token
        tagCompletion.acceptTag = accept
        const prefix = token.substring(1).toLowerCase()
        tagCompletion.matches = Array.from(tagCompletion.names).filter(name =>
                name.toLowerCase().startsWith(prefix) && excluded.indexOf(name) < 0)
        tagSuggestions.currentIndex = -1
        if (tagCompletion.matches.length > 0)
            tagCompletion.open()
        else
            tagCompletion.close()
    }

    function handleTagCompletionKey(field, event) {
        if (tagCompletion.owner !== field || !tagCompletion.opened
                || event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier | Qt.ShiftModifier))
            return false
        if (event.key === Qt.Key_Escape) {
            tagCompletion.dismiss()
            return true
        }
        if (event.key === Qt.Key_Down || event.key === Qt.Key_Up) {
            const last = tagCompletion.matches.length - 1
            tagSuggestions.currentIndex = tagSuggestions.currentIndex < 0
                    ? (event.key === Qt.Key_Down ? 0 : last)
                    : Math.max(0, Math.min(last, tagSuggestions.currentIndex + (event.key === Qt.Key_Down ? 1 : -1)))
            tagSuggestions.positionViewAtIndex(tagSuggestions.currentIndex, ListView.Contain)
            return true
        }
        if (event.key === Qt.Key_Tab
                || ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && tagSuggestions.currentIndex >= 0)) {
            tagCompletion.choose(Math.max(0, tagSuggestions.currentIndex))
            return true
        }
        return false
    }

    Popup {
        id: tagCompletion
        objectName: "tagCompletionPopup"
        property Item owner: null
        property var names: []
        property var matches: []
        property string token: ""
        property var acceptTag: null
        readonly property int rowHeight: root.touchMode ? 42 : 30
        parent: owner || root
        x: owner ? owner.cursorRectangle.x : 0
        y: owner ? owner.cursorRectangle.y + owner.cursorRectangle.height : 0
        width: Math.min(260, root.width)
        height: Math.min(6, matches.length) * rowHeight + verticalPadding * 2
        padding: 4
        margins: 4
        focus: false
        closePolicy: Popup.CloseOnPressOutside
        onOwnerChanged: if (!owner) close()

        function dismiss() {
            close()
            owner = null
            names = []
            matches = []
            token = ""
            acceptTag = null
        }

        function choose(index) {
            if (index < 0 || index >= matches.length || !owner || !owner.activeFocus || !acceptTag)
                return
            const name = matches[index]
            const accept = acceptTag
            dismiss()
            accept(name)
            dismiss()
        }

        Connections {
            target: tagCompletion.owner
            function onActiveFocusChanged() {
                if (tagCompletion.owner && !tagCompletion.owner.activeFocus)
                    tagCompletion.dismiss()
            }
        }

        contentItem: ListView {
            id: tagSuggestions
            clip: true
            model: tagCompletion.matches
            currentIndex: -1
            delegate: ItemDelegate {
                required property int index
                required property string modelData
                width: tagSuggestions.width
                height: tagCompletion.rowHeight
                text: "#" + modelData
                highlighted: index === tagSuggestions.currentIndex
                focusPolicy: Qt.NoFocus
                onClicked: tagCompletion.choose(index)
            }
            ScrollBar.vertical: ScrollBar {}
        }
    }

    function trailingViewportTop() {
        // mapToItem() is not itself a bindable property. Reading contentY and
        // contentHeight makes the geometry below update while scrolling or
        // while the final delegate changes height.
        const scrollDependency = contentY + contentHeight
        if (count <= 0)
            return 0
        const lastBlock = itemAtIndex(count - 1)
        if (!lastBlock)
            return height
        const bottom = lastBlock.mapToItem(root, 0, lastBlock.height).y
        return Math.max(0, Math.min(height, bottom))
    }

    // The ListView spacing is a real document boundary. A click inserts a
    // session-only empty text block there; dragging from the same area starts
    // selection at the boundary instead of being ignored.
    InterBlockHitLayer {
        editorView: root
        reorderController: editorReorderController
    }

    TrailingDocumentArea {
        editorView: root
        reorderController: editorReorderController
    }

    EditorBlockFactories {
        id: blockFactories
        editorView: root
        reorderController: editorReorderController
    }

    delegate: EditorBlockDelegate {
        editorView: root
        reorderController: editorReorderController
        textEditorComponent: blockFactories.textEditor
        tagLineEditorComponent: blockFactories.tagLineEditor
        codeBlockEditorComponent: blockFactories.codeBlockEditor
        headingEditorComponent: blockFactories.headingEditor
        blockQuoteEditorComponent: blockFactories.blockQuoteEditor
        listEditorComponent: blockFactories.listEditor
        tableEditorComponent: blockFactories.tableEditor
        mediaEditorComponent: blockFactories.mediaEditor
        attachmentEditorComponent: blockFactories.attachmentEditor
    }

}
