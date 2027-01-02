import QtQuick
import QtQuick.Controls

TextArea {
    id: blockArea
    required property var editorView
    required property var linkPopup
    objectName: "noteBlockTextArea"
    property bool titleDocument: false
    property bool codeDocument: false
    property string syntaxLanguage: ""
    property var spellingRanges: []
    property string contextWord: ""
    property string contextLink: ""
    property int contextStart: 0
    property int contextEnd: 0
    property var contextSuggestions: []
    property var commitText: function() {}
    property var keyHandler: null
    property int blockIndex: -1
    property int listItemIndex: -1
    property int tableRow: -1
    property int tableCellIndex: -1
    property string editorField: "text"
    property bool tableCell: false
    property bool canRemoveTableRow: false
    property bool canRemoveTableColumn: false
    property var insertRowAbove: null
    property var insertRowBelow: null
    property var removeRow: null
    property var insertColumnLeft: null
    property var insertColumnRight: null
    property var removeColumn: null
    readonly property bool renderedMarkdown: textFormat === TextEdit.MarkdownText
    readonly property bool linkHoverActive: editorMouseArea.containsMouse
                                            && editorMouseArea.hoveredRenderedLinkInfo !== null
    property bool primaryModifierDown: false
    property string sourceText: ""
    property bool syncingSourceText: false
    property bool sourceTextPending: false
    // The Android IME owns preedit composition. Never reserialize a live
    // QTextDocument while it is still replacing its predictive text.
    property bool androidImeWorkaround: Qt.platform.os === "android"
    property bool inputMethodCommitPending: false
    // Structured editors can handle Android IME commits (notably Return in
    // the title) without first publishing a duplicate multiline model row.
    property var finalizeInputMethodEdit: null
    property string observedPlainText: ""
    property bool observedPlainTextInitialized: false
    property bool discardEmptyBlockOnFocusLoss: false
    // A just-created delegate can report inactive while ListView is still
    // replacing the displaced item.  It is not a focus loss until this editor
    // has actually owned focus once.
    property bool hasReceivedActiveFocus: false
    // -1 follows the format at the cursor, 0 forces the next input off,
    // and 1 forces it on.  Keeping this state in the editor avoids
    // inserting placeholder text when a format button is pressed without
    // a selection.
    property int pendingBold: -1
    property int pendingItalic: -1
    property int pendingStrike: -1
    property int pendingUnderline: -1
    property int pendingCode: -1
    property int pendingFormatGeneration: 0
    font: editorView.editorFont
    wrapMode: TextEdit.Wrap
    verticalAlignment: TextEdit.AlignTop
    selectByMouse: !editorView.touchMode
    // The touch gesture layer owns focus and keyboard requests. TextEdit's
    // automatic show() runs in FocusIn, before Qt notifies the platform input
    // context of the new focus object; a second show() on the tap used to race
    // that focus change on Android.
    activeFocusOnPress: !editorView.touchMode
    // The editor's selection handles can cross block boundaries. Keep the
    // platform handles and menu out of this TextArea's touch gestures.
    inputMethodHints: editorView.touchMode ? Qt.ImhNoTextHandles | Qt.ImhNoEditMenu : Qt.ImhNone
    persistentSelection: true
    background: null
    leftPadding: editorView.touchMode ? 2 : 4
    rightPadding: editorView.touchMode ? 2 : 4
    topPadding: editorView.touchMode ? 4 : 0
    bottomPadding: editorView.touchMode ? 4 : 0
    function registerTextDocument() {
        if (!editorView.platformBackend)
            return
        if (codeDocument)
            editorView.platformBackend.registerCodeDocument(textDocument, syntaxLanguage)
        else
            editorView.platformBackend.registerTextDocument(textDocument, titleDocument)
    }

    function currentPlainText() {
        return getText(0, length)
    }

    function pendingInlineValue(style) {
        if (style === "bold")
            return pendingBold
        if (style === "italic")
            return pendingItalic
        if (style === "strike")
            return pendingStrike
        if (style === "underline")
            return pendingUnderline
        if (style === "code")
            return pendingCode
        return -1
    }

    function setPendingInlineValue(style, value) {
        if (style === "bold")
            pendingBold = value
        else if (style === "italic")
            pendingItalic = value
        else if (style === "strike")
            pendingStrike = value
        else if (style === "underline")
            pendingUnderline = value
        else if (style === "code")
            pendingCode = value
    }

    function hasPendingInlineStyle() {
        return pendingBold >= 0 || pendingItalic >= 0 || pendingStrike >= 0
                || pendingUnderline >= 0 || pendingCode >= 0
    }

    function clearPendingInlineStyles() {
        pendingBold = -1
        pendingItalic = -1
        pendingStrike = -1
        pendingUnderline = -1
        pendingCode = -1
        ++pendingFormatGeneration
    }

    function togglePendingInlineStyle(style) {
        if (!editorView.editorBackend
                || ["bold", "italic", "strike", "underline", "code"].indexOf(style) < 0)
            return false
        const pending = pendingInlineValue(style)
        const enabled = pending >= 0
                ? pending === 1
                : editorView.editorBackend.inlineFormatEnabled(textDocument, cursorPosition, style)
        setPendingInlineValue(style, enabled ? 0 : 1)
        forceActiveFocus()
        return true
    }

    function applyPendingInlineStyle(start, end) {
        if (!editorView.editorBackend || start < 0 || end <= start)
            return false
        let changed = false
        for (const style of ["bold", "italic", "strike", "underline", "code"]) {
            const value = pendingInlineValue(style)
            if (value >= 0)
                changed = editorView.editorBackend.setInlineFormat(textDocument, start, end,
                                                              style, value === 1) || changed
        }
        if (changed) {
            select(end, end)
            commitText(false)
            rememberPlainText()
        }
        return changed
    }

    function armPendingInlineFormatting(event) {
        if (!hasPendingInlineStyle() || selectionStart !== selectionEnd
                || event.text.length === 0
                || /[\r\n\u2028\u2029]/.test(event.text))
            return
        const start = cursorPosition
        const generation = pendingFormatGeneration
        Qt.callLater(function() {
            if (!blockArea || generation !== blockArea.pendingFormatGeneration
                    || !blockArea.activeFocus)
                return
            blockArea.applyPendingInlineStyle(start, blockArea.cursorPosition)
        })
    }

    function handleDocumentSelectionTextReplacement(event) {
        if (event.text.length === 0 || /[\u0000-\u001f\u007f\r\n\u2028\u2029]/.test(event.text))
            return false
        return editorView.replaceStructuredSelectionWithText(event.text, blockArea)
                || editorView.touchSelectionSpansEditors
    }

    function markdownRange(start, end) {
        if (codeDocument) {
            const plain = currentPlainText()
            const boundedStart = Math.max(0, Math.min(plain.length, Number(start)))
            const boundedEnd = Math.max(boundedStart, Math.min(plain.length, Number(end)))
            return plain.substring(boundedStart, boundedEnd)
        }
        return editorView.editorBackend.markdownSelection(textDocument, start, end)
    }

    function handleCodeIndent(event) {
        const modifiers = event.modifiers & (Qt.ShiftModifier | Qt.ControlModifier
                                              | Qt.AltModifier | Qt.MetaModifier)
        const outdent = event.key === Qt.Key_Backtab
                || (event.key === Qt.Key_Tab && modifiers === Qt.ShiftModifier)
        if (!codeDocument || (event.key !== Qt.Key_Tab && event.key !== Qt.Key_Backtab)
                || (modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)))
            return false

        const plain = currentPlainText()
        const selectionBegin = Math.min(selectionStart, selectionEnd)
        const selectionFinish = Math.max(selectionStart, selectionEnd)
        const firstLine = plain.lastIndexOf("\n", Math.max(0, selectionBegin - 1)) + 1
        const finalCharacter = selectionFinish > selectionBegin ? selectionFinish - 1 : selectionFinish
        const lastBreak = plain.indexOf("\n", finalCharacter)
        const lastLineEnd = lastBreak < 0 ? plain.length : lastBreak
        const lines = plain.substring(firstLine, lastLineEnd).split("\n")
        let changed = false
        let deltaBeforeStart = 0
        let deltaBeforeEnd = 0
        let lineStart = firstLine
        const transformed = lines.map(function(line) {
            let removed = 0
            let prefix = ""
            if (outdent) {
                if (line.startsWith("\t"))
                    removed = 1
                else {
                    const spaces = /^ {1,4}/.exec(line)
                    removed = spaces ? spaces[0].length : 0
                }
            } else {
                prefix = "    "
            }
            const delta = prefix.length - removed
            if (delta !== 0)
                changed = true
            if (selectionBegin > lineStart)
                deltaBeforeStart += selectionBegin < lineStart + removed
                        ? lineStart - selectionBegin : delta
            if (selectionFinish > lineStart)
                deltaBeforeEnd += selectionFinish < lineStart + removed
                        ? lineStart - selectionFinish : delta
            lineStart += line.length + 1
            return prefix + line.substring(removed)
        })
        if (!changed)
            return true

        const updated = plain.substring(0, firstLine) + transformed.join("\n")
                + plain.substring(lastLineEnd)
        return editorView.runEditTransaction("indent-code", function() {
            text = updated
            const start = Math.max(firstLine, selectionBegin + deltaBeforeStart)
            const end = Math.max(firstLine, selectionFinish + deltaBeforeEnd)
            select(start, end)
            commitText(true)
            rememberPlainText()
            return true
        })
    }

    // QTextDocument represents an empty Markdown paragraph with one block
    // separator, while its source uses two newlines. Structural commands
    // operate on source offsets, so convert the visual cursor position first.
    function markdownSourcePosition() {
        if (!renderedMarkdown || codeDocument)
            return cursorPosition
        return markdownRange(0, cursorPosition).length
    }

    function visualPositionForMarkdownSourcePosition(sourcePosition) {
        const target = Math.max(0, Number(sourcePosition))
        if (!renderedMarkdown || codeDocument)
            return Math.min(length, target)
        let low = 0
        let high = length
        while (low < high) {
            const middle = Math.floor((low + high) / 2)
            if (markdownRange(0, middle).length < target)
                low = middle + 1
            else
                high = middle
        }
        return low
    }

    function rememberPlainText() {
        observedPlainText = currentPlainText()
        observedPlainTextInitialized = true
    }

    function flushToModel() {
        if (syncingSourceText || (androidImeWorkaround && inputMethodComposing))
            return false
        const current = currentPlainText()
        if (observedPlainTextInitialized && current === observedPlainText)
            return false
        commitText(false)
        rememberPlainText()
        return true
    }

    function applySourceText(force) {
        sourceTextPending = false
        if (!force && text === sourceText) {
            rememberPlainText()
            return false
        }
        // Assigning TextArea.text resets both the cursor and the selection.
        // Model synchronization commonly happens exactly when a toolbar
        // button or another window takes focus, so preserve the user's view
        // state across the assignment.
        const oldCursor = cursorPosition
        const oldSelectionStart = selectionStart
        const oldSelectionEnd = selectionEnd
        syncingSourceText = true
        text = sourceText
        if (renderedMarkdown && (sourceText.indexOf("ANYKEEPINSOPEN7F3A:") >= 0
                                 || sourceText.indexOf("ANYKEEPCODEOPEN7F3A:") >= 0)
                && typeof editorView.editorBackend !== "undefined" && editorView.editorBackend !== null)
            editorView.editorBackend.applyInlineHtmlFormatting(textDocument)
        syncingSourceText = false
        const restoredStart = Math.max(0, Math.min(length, oldSelectionStart))
        const restoredEnd = Math.max(0, Math.min(length, oldSelectionEnd))
        const restoredCursor = Math.max(0, Math.min(length, oldCursor))
        if (restoredStart !== restoredEnd) {
            if (oldCursor === oldSelectionStart)
                select(restoredEnd, restoredStart)
            else
                select(restoredStart, restoredEnd)
        } else {
            cursorPosition = restoredCursor
        }
        rememberPlainText()
        Qt.callLater(function() {
            if (blockArea)
                inlineElementLayer.refresh()
        })
        return true
    }

    function retainTextPrefix(position) {
        const end = Math.max(0, Math.min(length, Number(position)))
        // A structural split has already committed this prefix to the model.
        // Remove only the suffix; assigning text would rebuild every text run
        // and briefly collapse the editor's layout when focus moves away.
        syncingSourceText = true
        try {
            if (end < length)
                remove(end, length)
            sourceTextPending = false
            rememberPlainText()
        } finally {
            syncingSourceText = false
        }
        Qt.callLater(function() {
            if (blockArea)
                inlineElementLayer.refresh()
        })
    }

    function insertExternalText(value, position) {
        value = String(value || "").replace(/\r\n/g, "\n").replace(/\r/g, "\n")
        if (value.length === 0)
            return false
        const splitEmptyTitle = titleDocument && currentPlainText().length === 0
                && value.indexOf("\n") >= 0
        const insertionPosition = Math.max(0, Math.min(length, Number(position)))
        return editorView.runEditTransaction("drop-text", function() {
            editorView.clearDocumentSelection()
            forceActiveFocus()
            // Use the same plain-text insertion primitive as Ctrl+V. It owns
            // newline normalization and creates QTextDocument paragraphs that
            // survive Markdown/plain-text format round trips.
            const end = editorView.editorBackend.insertPlainText(
                            textDocument, insertionPosition, insertionPosition, value)
            if (end < 0)
                return false
            cursorPosition = end
            commitText(false)
            if (splitEmptyTitle) {
                applyPendingSourceText()
                editorView.activeEditor = null
                Qt.callLater(function() { editorView.focusBlock(1, true) })
            }
            rememberPlainText()
            return true
        })
    }

    function externalDropText(drop) {
        let value = drop && drop.text !== undefined ? String(drop.text || "") : ""
        if (value.length === 0 && drop && drop.formats !== undefined
                && typeof drop.getDataAsString === "function") {
            for (const format of drop.formats) {
                if (String(format).indexOf("text/plain") === 0) {
                    value = String(drop.getDataAsString(format) || "")
                    if (value.length > 0)
                        break
                }
            }
        }
        return value
    }

    function externalDragHasText(drag) {
        if (!drag)
            return false
        if (drag.hasText !== undefined && drag.hasText)
            return true
        if (drag.formats !== undefined) {
            for (const format of drag.formats) {
                if (String(format).indexOf("text/plain") === 0)
                    return true
            }
        }
        return false
    }

    function acceptExternalTextDrag(drag) {
        if (!externalDragHasText(drag)) {
            drag.accepted = false
            return false
        }
        if (typeof drag.acceptProposedAction === "function")
            drag.acceptProposedAction()
        else
            drag.accepted = true
        return true
    }

    function selectLineAt(position) {
        const plain = currentPlainText()
        position = Math.max(0, Math.min(plain.length, Number(position)))
        let start = plain.lastIndexOf("\n", Math.max(0, position - 1))
        start = start < 0 ? 0 : start + 1
        let end = plain.indexOf("\n", position)
        if (end < 0)
            end = plain.length
        select(start, end)
    }

    function synchronizeSourceText(force) {
        if (activeFocus || (androidImeWorkaround && inputMethodComposing)) {
            sourceTextPending = true
            return false
        }
        return applySourceText(force)
    }

    function applyPendingSourceText() {
        if (!sourceTextPending || (androidImeWorkaround && inputMethodComposing))
            return false
        return applySourceText(true)
    }

    function shouldCommitTextChange(allowed) {
        if (syncingSourceText)
            return false
        if (androidImeWorkaround && inputMethodComposing) {
            inputMethodCommitPending = true
            return false
        }
        const current = currentPlainText()
        if (!observedPlainTextInitialized) {
            observedPlainText = current
            observedPlainTextInitialized = true
            return false
        }
        return Boolean(allowed) && current !== observedPlainText
    }

    function commitChangedText(allowed) {
        if (!shouldCommitTextChange(allowed))
            return false
        commitText(true)
        rememberPlainText()
        return true
    }

    onInputMethodComposingChanged: {
        if (androidImeWorkaround && !inputMethodComposing && inputMethodCommitPending) {
            inputMethodCommitPending = false
            // Let Qt apply the final commit and cursor replacement before
            // serializing Markdown and notifying NoteBlockModel. One commit,
            // regardless of how many predictive candidates the IME emitted.
            Qt.callLater(function() {
                if (blockArea && !blockArea.inputMethodComposing) {
                    if (blockArea.finalizeInputMethodEdit && blockArea.finalizeInputMethodEdit())
                        return
                    blockArea.commitChangedText(blockArea.activeFocus)
                }
            })
        }
    }

    onSourceTextChanged: {
        synchronizeSourceText()
        Qt.callLater(function() {
            if (blockArea) {
                blockArea.registerTextDocument()
                inlineElementLayer.refresh()
            }
        })
    }
    onTextFormatChanged: Qt.callLater(function() {
        if (blockArea) {
            blockArea.registerTextDocument()
            inlineElementLayer.refresh()
        }
    })
    onTitleDocumentChanged: registerTextDocument()
    onSyntaxLanguageChanged: registerTextDocument()
    onActiveFocusChanged: {
        if (activeFocus) {
            hasReceivedActiveFocus = true
            if (!codeDocument && editorView.platformBackend
                    && typeof editorView.platformBackend.setActiveSpellCheckDocument === "function") {
                editorView.platformBackend.setActiveSpellCheckDocument(textDocument)
                spellRefresh.restart()
            }
            editorView.clearPendingInsertionBoundary()
            editorView.clearMediaSelection()
                        editorView.clearAttachmentSelection()
            editorView.activeTagLineIndex = -1
            editorView.activeEditor = this
            rememberPlainText()
            // Focus handed back by window activation or a closing popup keeps
            // the document where the user left it, even away from the caret.
            if (focusReason !== Qt.ActiveWindowFocusReason && focusReason !== Qt.PopupFocusReason)
                editorView.scheduleCursorVisibility(this)
            // Issue exactly one request after the focus handover. Even with
            // an open keyboard, Qt's Android input context needs this to bind
            // its cursor updates and input hints to the new text item.
            if (editorView.touchMode && !readOnly)
                Qt.inputMethod.show()
        } else {
            clearPendingInlineStyles()
            if (discardEmptyBlockOnFocusLoss && hasReceivedActiveFocus)
                editorView.scheduleDiscardEmptyInsertedParagraph(this)
            if (sourceTextPending)
                synchronizeSourceText()
        }
    }
    onCursorPositionChanged: editorView.scheduleCursorVisibility(blockArea)
    onWidthChanged: inlineElementLayer.invalidateGeometry()
    onHeightChanged: inlineElementLayer.invalidateGeometry()
    onFontChanged: {
        // A quote can apply its italic font before the editor view is assigned.
        if (!editorView)
            return
        // Inline code keeps the size it was imported with otherwise.
        const backend = editorView.editorBackend
        if (renderedMarkdown && !codeDocument && backend && typeof backend.refreshInlineCodeSize === "function")
            backend.refreshInlineCodeSize(textDocument)
        inlineElementLayer.invalidateGeometry()
    }
    Component.onCompleted: {
        synchronizeSourceText(true)
        editorView.registerEditor(blockArea)
        registerTextDocument()
        if (activeFocus && !codeDocument && editorView.platformBackend
                && typeof editorView.platformBackend.setActiveSpellCheckDocument === "function")
            editorView.platformBackend.setActiveSpellCheckDocument(textDocument)
        rememberPlainText()
        inlineElementLayer.refresh()
        spellRefresh.restart()
    }
    Component.onDestruction: editorView.unregisterEditor(blockArea)

    Timer {
        id: spellRefresh
        interval: 0
        onTriggered: {
            const ranges = editorView.platformBackend && !blockArea.codeDocument
                    ? editorView.platformBackend.spellCheckRanges(blockArea.textDocument) : []
            // Only the focused document is checked; every other editor, e.g.
            // each cell of a large table, keeps reporting nothing.
            if (ranges.length === 0 && blockArea.spellingRanges.length === 0)
                return
            blockArea.spellingRanges = ranges
            if (spellingCanvasLoader.item)
                spellingCanvasLoader.item.requestPaint()
        }
    }

    Connections {
        target: editorView
        function onPlatformBackendChanged() {
            blockArea.registerTextDocument()
            if (blockArea.activeFocus && !blockArea.codeDocument
                    && editorView.platformBackend
                    && typeof editorView.platformBackend.setActiveSpellCheckDocument === "function") {
                editorView.platformBackend.setActiveSpellCheckDocument(blockArea.textDocument)
                spellRefresh.restart()
            }
        }
    }

    Connections {
        target: editorView.platformBackend
        ignoreUnknownSignals: true
        function onHighlightingChanged() { spellRefresh.restart() }
    }

    Connections {
        target: blockArea
        function onTextChanged() {
            // A queued paint can run before the next highlighting pass. Its
            // offsets belong to the previous text, even on same-length edits.
            if (blockArea.spellingRanges.length)
                blockArea.spellingRanges = []
            if (editorMouseArea.hoveredPlainLinkInfo || editorMouseArea.hoveredRenderedLinkInfo)
                editorMouseArea.clearPlainLinkHover()
            spellRefresh.restart()
        }
        function onSelectedTextChanged() {
            if (editorView.addressSelection)
                editorView.projectAddressSelection(blockArea)
            else if (!editorView.mouseSelectionActive)
                editorView.scheduleSelectionStateRefresh()
        }
    }

    // Structural paste must run before TextArea's built-in rich-text
    // importer; otherwise an office HTML table becomes an embedded
    // QTextDocument table instead of a NoteBlockModel table.
    Keys.priority: Keys.BeforeItem
    Keys.onPressed: function(event) {
        armPendingInlineFormatting(event)
        inlineElementLayer.armDateShortcut(event)
        if (event.key === Qt.Key_Control || event.key === Qt.Key_Meta) {
            primaryModifierDown = true
            editorMouseArea.refreshPlainLinkHover(event.modifiers)
            plainLinkHoverCanvas.requestPaint()
        }
        if (editorView.handleTagCompletionKey(blockArea, event)) {
            event.accepted = true
        } else if (event.matches(StandardKey.Find)) {
            editorView.findRequested()
            event.accepted = true
        } else if (event.matches(StandardKey.Undo) && editorView.editorBackend.undo()) {
            event.accepted = true
        } else if (event.matches(StandardKey.Redo) && editorView.editorBackend.redo()) {
            event.accepted = true
        } else if (blockArea.handleCodeIndent(event)) {
            event.accepted = true
        } else if (!blockArea.codeDocument && blockArea.handleLinkSpaceExit(event)) {
            event.accepted = true
        } else if (blockArea.handleDocumentSelectionTextReplacement(event)) {
            event.accepted = true
        } else if ((event.key === Qt.Key_Delete || event.key === Qt.Key_Backspace)
                   && inlineElementLayer.deleteDateAtCursor(event.key === Qt.Key_Backspace)) {
            event.accepted = true
        } else if ((event.key === Qt.Key_Delete || event.key === Qt.Key_Backspace)
                && editorView.deleteStructuredSelection(event.key === Qt.Key_Backspace)) {
            event.accepted = true
        } else if (editorView.handleEmptyTextBlockDeletion(event, blockArea)) {
            event.accepted = true
        } else if (editorView.handleAdjacentImageDeletion(event, blockArea)) {
            event.accepted = true
        } else if (editorView.handleAdjacentTextBlockMerge(event, blockArea)) {
            event.accepted = true
        } else if (editorView.handleStructuredEnter(event, blockArea)) {
            event.accepted = true
        } else if (!blockArea.codeDocument && editorView.handleInlineFormatting(event, blockArea)) {
            event.accepted = true
        } else if (editorView.handleKeyboardSelection(event, blockArea)) {
            event.accepted = true
        } else if (keyHandler && keyHandler(event)) {
            event.accepted = true
        } else if (!blockArea.codeDocument && blockArea.handleLinkEnterExit(event)) {
            event.accepted = true
        } else if (editorView.handleBlockBoundaryNavigation(event, blockArea)) {
            event.accepted = true
        } else if (event.matches(StandardKey.SelectAll)) {
            editorView.selectAllDocument()
            event.accepted = true
        } else if (event.matches(StandardKey.Copy) && editorView.copyActiveSelection()) {
            event.accepted = true
        } else if (event.matches(StandardKey.Cut) && editorView.cutActiveSelection()) {
            event.accepted = true
        } else if (event.matches(StandardKey.Paste) && editorView.pasteClipboard()) {
            event.accepted = true
        }
    }

    Keys.onReleased: function(event) {
        if (event.key === Qt.Key_Control || event.key === Qt.Key_Meta) {
            primaryModifierDown = false
            editorMouseArea.refreshPlainLinkHover(event.modifiers)
            plainLinkHoverCanvas.requestPaint()
        }
    }

    function handleLinkSpaceExit(event) {
        if (!renderedMarkdown || event.key !== Qt.Key_Space
                || event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)
                || selectionStart !== selectionEnd || cursorPosition <= 0
                || getText(cursorPosition - 1, cursorPosition) !== " ") {
            return false
        }

        const position = cursorPosition
        const info = editorView.editorBackend.linkInfo(textDocument, position - 1, position)
        if (!info.valid || !info.href || info.end !== position)
            return false

        return editorView.runEditTransaction("leave-link", function() {
            const result = editorView.editorBackend.setLink(textDocument, position - 1, position, "")
            if (result < 0)
                return false

            cursorPosition = position
            commitText(false)
            return true
        })
    }

    function handleLinkEnterExit(event) {
        if (!renderedMarkdown
                || (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter)
                || event.modifiers || selectionStart !== selectionEnd
                || cursorPosition <= 0) {
            return false
        }

        const position = cursorPosition
        const info = editorView.editorBackend.linkInfo(textDocument, position - 1, position)
        if (!info.valid || !info.href || info.end !== position)
            return false

        return editorView.runEditTransaction("leave-link", function() {
            const end = editorView.editorBackend.insertPlainText(textDocument, position, position, "\n")
            if (end < 0)
                return false
            cursorPosition = end
            commitText(false)
            rememberPlainText()
            return true
        })
    }

    function isSpellingError(position) {
        for (const range of spellingRanges) {
            if (position >= range.start && position < range.start + range.length)
                return true
        }
        return false
    }

    function replaceContextWord(replacement) {
        editorView.runEditTransaction("spell-replace", function() {
            remove(contextStart, contextEnd)
            insert(contextStart, replacement)
            cursorPosition = contextStart + replacement.length
            commitText(false)
        })
    }

    function refreshSpelling() { spellRefresh.restart() }

    function followLink(href) {
        if (/^anykeep:/i.test(String(href).trim()))
            editorView.noteLinkRequested(String(href).trim())
        else
            Qt.openUrlExternally(href)
    }

    onLinkActivated: link => followLink(link)

    function plainLinkInfoAtPosition(position) {
        if (codeDocument)
            return null
        const source = text
        let match
        const markdownLink = /\[[^\]]*\]\(([^)\s]+)\)/g
        while ((match = markdownLink.exec(source)) !== null) {
            const end = match.index + match[0].length
            if (position >= match.index && position < end)
                return { href: match[1], start: match.index, end: end }
        }
        const rawUrl = /(?:(?:https?|ftp|anykeep):\/\/|www\.)[^\s<>{}\[\]"']+/gi
        while ((match = rawUrl.exec(source)) !== null) {
            let visibleUrl = match[0]
            while (visibleUrl.length > 0 && ".,;:!?".indexOf(visibleUrl[visibleUrl.length - 1]) >= 0)
                visibleUrl = visibleUrl.slice(0, -1)
            const end = match.index + visibleUrl.length
            if (position >= match.index && position < end) {
                return {
                    href: visibleUrl.indexOf("www.") === 0 ? "https://" + visibleUrl : visibleUrl,
                    start: match.index,
                    end: end
                }
            }
        }
        return null
    }

    function plainLinkAtPosition(position) {
        const info = plainLinkInfoAtPosition(position)
        return info ? info.href : ""
    }

    function renderedLinkInfoAt(x, y) {
        if (!renderedMarkdown || !editorView.editorBackend)
            return null
        const position = positionAt(x, y)
        if (position < 0 || position >= length)
            return null
        const info = editorView.editorBackend.linkInfo(textDocument, position, position + 1)
        return info && info.valid && info.href ? info : null
    }

    InlineElementLayer {
        id: inlineElementLayer
        anchors.fill: parent
        editor: blockArea
        editorView: blockArea.editorView
    }

    Timer {
        id: renderedLinkHoverTimer
        interval: 700
        onTriggered: {
            const info = editorMouseArea.hoveredRenderedLinkInfo
            if (!blockArea.renderedMarkdown || !editorMouseArea.containsMouse || !info)
                return
            if (linkPopup.visible && !linkPopup.hoverMode)
                return
            linkPopup.openFor(blockArea, info.start, info.end, info.href, false)
        }
    }

    Timer {
        id: modifierStatePoll
        interval: 50
        repeat: true
        running: editorMouseArea.containsMouse && !blockArea.renderedMarkdown
        onTriggered: {
            const pressed = editorView.editorBackend.primaryModifierPressed()
            if (blockArea.primaryModifierDown === pressed)
                return
            blockArea.primaryModifierDown = pressed
            editorMouseArea.refreshPlainLinkHover(pressed ? Qt.ControlModifier : Qt.NoModifier)
            plainLinkHoverCanvas.requestPaint()
        }
    }

    MouseArea {
        id: editorMouseArea
        anchors.fill: parent
        z: 20
        enabled: !editorView.touchMode
        acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
        hoverEnabled: true
        preventStealing: true
        cursorShape: (blockArea.renderedMarkdown && hoveredRenderedLink.length > 0)
                     || (!blockArea.renderedMarkdown && blockArea.primaryModifierDown
                         && hoveredPlainLinkInfo !== null)
                     ? Qt.PointingHandCursor : Qt.IBeamCursor
        property bool selecting: false
        property bool selectionMoved: false
        property real hoverX: -1
        property real hoverY: -1
        property string hoveredRenderedLink: ""
        property var hoveredRenderedLinkInfo: null
        property var hoveredPlainLinkInfo: null
        property double lastDoubleClickTimestamp: 0
        property bool tripleClickActive: false

        function clearPlainLinkHover() {
            renderedLinkHoverTimer.stop()
            hoveredRenderedLink = ""
            hoveredRenderedLinkInfo = null
            hoveredPlainLinkInfo = null
            plainLinkHoverCanvas.requestPaint()
        }

        function refreshPlainLinkHover(modifiers) {
            if (hoverX < 0 || hoverY < 0) {
                clearPlainLinkHover()
                return
            }
            if (blockArea.renderedMarkdown) {
                hoveredPlainLinkInfo = null
                const info = blockArea.renderedLinkInfoAt(hoverX, hoverY)
                const changed = !hoveredRenderedLinkInfo || !info
                        || hoveredRenderedLinkInfo.start !== info.start
                        || hoveredRenderedLinkInfo.end !== info.end
                        || hoveredRenderedLinkInfo.href !== info.href
                hoveredRenderedLink = info ? info.href : ""
                hoveredRenderedLinkInfo = info
                if (hoveredRenderedLinkInfo && changed)
                    renderedLinkHoverTimer.restart()
                else if (!hoveredRenderedLinkInfo)
                    renderedLinkHoverTimer.stop()
                plainLinkHoverCanvas.requestPaint()
                return
            }

            renderedLinkHoverTimer.stop()
            hoveredRenderedLink = ""
            hoveredRenderedLinkInfo = null
            const primaryModifier = blockArea.primaryModifierDown
                    || Boolean(modifiers & (Qt.ControlModifier | Qt.MetaModifier))
            if (!primaryModifier) {
                clearPlainLinkHover()
                return
            }
            const position = blockArea.positionAt(hoverX, hoverY)
            hoveredPlainLinkInfo = blockArea.plainLinkInfoAtPosition(position)
            plainLinkHoverCanvas.requestPaint()
        }
        onPressed: function(mouse) {
            editorView.editorBackend.updateHistoryViewState(editorView.captureEditorState(), true)
            const position = blockArea.positionAt(mouse.x, mouse.y)
            if (mouse.button === Qt.MiddleButton) {
                blockArea.forceActiveFocus()
                editorView.activeEditor = blockArea
                const pasted = editorView.runEditTransaction("paste-primary", function() {
                    const end = editorView.editorBackend.pastePrimarySelection(
                                    blockArea.textDocument, position, position)
                    if (end < 0)
                        return false
                    blockArea.cursorPosition = end
                    blockArea.commitText(false)
                    blockArea.rememberPlainText()
                    return true
                })
                mouse.accepted = pasted
                return
            }
            if (mouse.button === Qt.LeftButton) {
                if (Date.now() - lastDoubleClickTimestamp < 650) {
                    lastDoubleClickTimestamp = 0
                    blockArea.forceActiveFocus()
                    editorView.activeEditor = blockArea
                    editorView.clearDocumentSelection()
                    blockArea.selectLineAt(position)
                    tripleClickActive = true
                    selecting = false
                    editorView.mouseSelectionActive = false
                    Qt.callLater(function() { editorView.copyDocumentSelectionToPrimary() })
                    mouse.accepted = true
                    return
                }
                blockArea.forceActiveFocus()
                editorView.activeEditor = blockArea
                editorView.selectionAnchorEditor = blockArea
                editorView.selectionAnchorPosition = position
                editorView.clearDocumentSelection()
                editorView.setEditorSelection(blockArea, position, position)
                editorView.mouseSelectionActive = true
                selecting = true
                selectionMoved = false
                mouse.accepted = true
                return
            }
            blockArea.forceActiveFocus()
            editorView.openEditorContextMenu(blockArea, mouse.x, mouse.y)
            mouse.accepted = true
        }
        onPositionChanged: function(mouse) {
            hoverX = mouse.x
            hoverY = mouse.y
            if (mouse.buttons === Qt.NoButton)
                refreshPlainLinkHover(mouse.modifiers)
            if (!selecting || !(mouse.buttons & Qt.LeftButton))
                return
            const started = Date.now()
            selectionMoved = true
            if (mouse.x >= 0 && mouse.y >= 0 && mouse.x <= blockArea.width && mouse.y <= blockArea.height) {
                editorView.applyDocumentSelection(editorView.selectionAnchorEditor, editorView.selectionAnchorPosition,
                                            blockArea, blockArea.positionAt(mouse.x, mouse.y))
                const elapsed = Date.now() - started
                if (elapsed >= 8)
                    console.info("QML selection move slow: path=local duration=" + elapsed
                                 + "ms editors=" + editorView.editors.length)
                return
            }
            const globalPosition = blockArea.mapToItem(editorView, mouse.x, mouse.y)
            editorView.applyMouseDocumentSelection(editorView.selectionAnchorEditor,
                                                   editorView.selectionAnchorPosition,
                                                   globalPosition.x, globalPosition.y)
            const elapsed = Date.now() - started
            if (elapsed >= 8)
                console.info("QML selection move slow: path=cross-editor duration=" + elapsed
                             + "ms editors=" + editorView.editors.length)
        }
        onReleased: function(mouse) {
            if (mouse.button === Qt.LeftButton) {
                if (tripleClickActive) {
                    tripleClickActive = false
                    editorView.scheduleSelectionStateRefresh()
                    return
                }
                if (!selectionMoved) {
                    const position = blockArea.positionAt(mouse.x, mouse.y)
                    if (blockArea.renderedMarkdown) {
                        const info = blockArea.renderedLinkInfoAt(mouse.x, mouse.y)
                        if (info)
                            blockArea.followLink(info.href)
                    } else if (mouse.modifiers & (Qt.ControlModifier | Qt.MetaModifier)) {
                        const link = blockArea.plainLinkAtPosition(position)
                        if (link.length > 0)
                            blockArea.followLink(link)
                    }
                }
                selecting = false
                editorView.mouseSelectionActive = false
                if (selectionMoved)
                    editorView.copyDocumentSelectionToPrimary()
                editorView.scheduleSelectionStateRefresh()
                editorView.selectionAnchorEditor = null
            }
        }
        onExited: {
            hoverX = -1
            hoverY = -1
            clearPlainLinkHover()
            linkPopup.scheduleHoverClose(blockArea)
        }
        onDoubleClicked: function(mouse) {
            if (mouse.button !== Qt.LeftButton)
                return
            blockArea.cursorPosition = blockArea.positionAt(mouse.x, mouse.y)
            blockArea.selectWord()
            editorView.wholeDocumentSelected = false
            lastDoubleClickTimestamp = Date.now()
            Qt.callLater(function() { editorView.copyDocumentSelectionToPrimary() })
        }
    }

    DropArea {
        anchors.fill: parent
        z: 19
        onEntered: function(drag) { blockArea.acceptExternalTextDrag(drag) }
        onPositionChanged: function(drag) { blockArea.acceptExternalTextDrag(drag) }
        onDropped: function(drop) {
            const value = blockArea.externalDropText(drop)
            if (!blockArea.insertExternalText(value, blockArea.positionAt(drop.x, drop.y)))
                return
            if (typeof drop.acceptProposedAction === "function")
                drop.acceptProposedAction()
            else
                drop.accepted = true
        }
    }

    MouseArea {
        anchors.fill: parent
        z: 20
        enabled: editorView.touchMode
        acceptedButtons: Qt.LeftButton
        // Own the press through release: a passive TapHandler allows the
        // underlying TextArea to collapse the word selection on release.
        property bool selectedOnHold: false
        onPressed: selectedOnHold = false
        onClicked: function(mouse) {
            if (selectedOnHold)
                return
            editorView.clearDocumentSelection()
            const alreadyFocused = blockArea.activeFocus
            blockArea.forceActiveFocus(Qt.MouseFocusReason)
            blockArea.cursorPosition = blockArea.positionAt(mouse.x, mouse.y)
            // A new focus target requests the panel in onActiveFocusChanged.
            // A repeat tap only needs to reopen a manually dismissed panel.
            if (alreadyFocused && !blockArea.readOnly && !Qt.inputMethod.visible)
                Qt.inputMethod.show()
        }
        onPressAndHold: function(mouse) {
            selectedOnHold = true
            if (!editorView.beginTouchSelection(blockArea, mouse.x, mouse.y) && !blockArea.inputMethodComposing)
                editorView.openEditorContextMenu(blockArea, mouse.x, mouse.y)
        }
    }

    Canvas {
        id: plainLinkHoverCanvas
        anchors.fill: parent
        z: 15
        visible: !blockArea.renderedMarkdown && blockArea.primaryModifierDown
                 && editorMouseArea.hoveredPlainLinkInfo !== null
        onVisibleChanged: requestPaint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            if (!visible || !editorMouseArea.hoveredPlainLinkInfo)
                return

            const info = editorMouseArea.hoveredPlainLinkInfo
            if (info.start < 0 || info.end > blockArea.length)
                return
            ctx.strokeStyle = blockArea.palette.link
            ctx.lineWidth = 1.5
            let segmentLeft = -1
            let segmentY = 0
            for (let position = info.start; position < info.end; ++position) {
                const current = blockArea.positionToRectangle(position)
                const next = blockArea.positionToRectangle(position + 1)
                let right = next.y === current.y && next.x > current.x
                        ? next.x
                        : current.x + Math.max(current.width, editorView.editorFontAverageCharacterWidth)
                if (segmentLeft < 0) {
                    segmentLeft = current.x
                    segmentY = current.y + current.height - 1
                }
                if (next.y !== current.y || position === info.end - 1) {
                    ctx.beginPath()
                    ctx.moveTo(segmentLeft, segmentY)
                    ctx.lineTo(right, segmentY)
                    ctx.stroke()
                    segmentLeft = -1
                }
            }
        }
    }

    // A Canvas per editor is costly when a note has hundreds of table cells.
    // Create it only while the editor has spelling errors to draw.
    Loader {
        id: spellingCanvasLoader
        anchors.fill: parent
        z: 10
        active: blockArea.spellingRanges.length > 0
        sourceComponent: Component {
            Canvas {
                id: spellingCanvas
                Component.onCompleted: requestPaint()
                function drawWave(ctx, left, right, y) {
                    if (right <= left)
                        return
                    ctx.beginPath()
                    ctx.moveTo(left, y)
                    let up = true
                    for (let x = left + 2; x < right; x += 2) {
                        ctx.lineTo(x, y + (up ? -1.5 : 1.5))
                        up = !up
                    }
                    ctx.lineTo(right, y)
                    ctx.stroke()
                }
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()
                onPaint: {
                    const ctx = getContext("2d")
                    ctx.clearRect(0, 0, width, height)
                    ctx.strokeStyle = "#d32f2f"
                    ctx.lineWidth = 1.25
                    for (const range of blockArea.spellingRanges) {
                        const end = range.start + range.length
                        if (range.start < 0 || end > blockArea.length)
                            continue
                        let segmentLeft = -1
                        let segmentY = 0
                        for (let position = range.start; position < end; ++position) {
                            const current = blockArea.positionToRectangle(position)
                            const next = blockArea.positionToRectangle(position + 1)
                            let right = next.y === current.y ? next.x : current.x + current.width
                            if (right <= current.x)
                                right = current.x + Math.max(2, current.width)
                            const y = current.y + current.height - 1.5
                            if (segmentLeft < 0) {
                                segmentLeft = current.x
                                segmentY = y
                            }
                            if (next.y !== current.y || position === end - 1) {
                                drawWave(ctx, segmentLeft, right, segmentY)
                                segmentLeft = -1
                            }
                        }
                    }
                }
            }
        }
    }
}
